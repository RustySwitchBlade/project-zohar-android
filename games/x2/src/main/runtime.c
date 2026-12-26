#include "common.h"
#include "main/enemy_1.h"
#include "shared.h"
#include "main/elevator.h"
#include "main/gifState.h"
#include "main/runtime_enepc.h"
#include "main/uwamono_record_init.h"
#include "main/talk_natives.h"
#include "main/xenoActor.h"
#include "main/sef.h"
#include "main/game_data.h"
#include "main/ytachi_test.h"
#include "main/uwamono_objx.h"
#include "main/runtime.h"
#include "main/uwamono_record.h"
#include "ov01/sb_vm.h"
#include "ov01/sb_natives.h"
#include "ov01/data_record_get.h"
#include "main/nml_model_set.h"
#include "main/init_uwamono_sys.h"
#include "main/res_get_path.h"
#include "main/srs_file.h"
#include "ov01/data_box.h"
#include "ov01/calc.h"
#include "main/msg_state.h"
#include "main/text_box.h"
#include "main/menu_selection.h"
#include "main/get_ladder.h"
#include "main/game_map_object.h"
#include "main/xgl_flags.h"
#include "main/game_camera.h"
#include "main/fade_ctrl.h"

#include "main/xgl_2.h"
#include "main/sound_driver.h"
#include "main/game_movie.h"
#include "main/se_bank_load.h"
#include "main/vibration.h"
#include "x2_text.h"
#include "x2_debug_actions.h"

/* A bit of gameWork.control; game_camera.h cannot be included here, its record types clash with this file's. */
#define CONTROL_SCRIPTED 0x8000 /* include/main/game_data.h */

/* Native "setNumber": key, [kind], [entry], [fourth], [fifth]: creates the record of key (an omitted
 * kind releases the record instead). A string entry names a table entry, or an effect for MAP_KIND_EFFECT. */
int x2_runtimeSetNumber(SbThread *thread) {
    int key;
    int kind;
    int entry;
    int fourth;

    if (x2_VM_PLUGIN_CNT_GET(thread) < 3) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    if (x2_vmArgTagIsZero(thread, 2) != 0) {
        x2_uwamonoReleaseRecord(x2_uwamonoFindIndexByShortKey((short)key));
        return 1;
    }
    kind = x2_vmArgGet(thread, 2);
    if (x2_vmArgTagIsZero(thread, 3) != 0) {
        entry = -1;
    } else if (x2_vmArgGetHigh(thread, 3) == 3) {
        if (kind != MAP_KIND_EFFECT) {
            entry = x2_pxyFindEntryIndex(x2_mapObjectTable, x2_vmKeyedEntryGet(thread, x2_vmArgGet(thread, 3)));
            if (entry == -1) {
                return 0;
            }
        } else {
            entry = x2_srsEffectNameToID(x2_vmKeyedEntryGet(thread, x2_vmArgGet(thread, 3)));
        }
    } else {
        entry = x2_vmArgGet(thread, 3);
    }
    if (x2_vmArgTagIsZero(thread, 4) != 0) {
        fourth = -1;
    } else {
        fourth = x2_vmArgGet(thread, 4);
    }
    return x2_uwamonoCreateRecord(key, kind, entry, fourth, x2_vmArgTagIsZero(thread, 5) != 0 ? -1 : x2_vmArgGet(thread, 5));
}

/* Creates the map object record for key, kind and entry in the first free slot and returns its index, or -1
 * when fourth names a key row that the gate bytes hide. The kind decides how the record is set up. */
int x2_uwamonoCreateRecord(int key, int kind, int entry, int fourth, int fifth) {
    UwamonoRecord *record;
    struct XenoActor *actor;
    UwamonoState *state;
    UwamonoPose *table;
    UsableItemRecord *hitAction;
    EsAccessoryRecord *item;
    TextRecord8 *record8;
    int *res = 0;
    CdFileSetHeader *resources;
    int index;
    int row = -1;
    int set;
    int arg;
    int i;
    UwamonoKeyRow *keyRows;
    Vector4 position;
    Vector4 rotation;

    if (kind == MAP_KIND_ACTOR && fourth != -1) {
        for (i = 0; i < 512; i++) {
            keyRows = x2_uwamonoKeyRowTable;
            if (keyRows[i].key == fourth) {
                row = i;
                break;
            }
        }
        if (i == 512) {
            return -1;
        }
        set = x2_gameWork.control & 0x800;
        if (x2_gameWork.rowFlags[set != 0][row] == 1) {
            if (set == 0) {
                if (x2_uwamonoKeyRowTable[row].gateIfClear == 0) {
                    return -1;
                }
            } else {
                if (x2_uwamonoKeyRowTable[row].gateIfSet == 0) {
                    return -1;
                }
            }
        }
        entry = x2_uwamonoKeyRowTable[row].value;
    }

    index = x2_uwamonoCountLeadingInUse();
    record = &x2_uwamonoRecords[index];
    record->id = (short)key;
    record->kind = kind;
    record->key = entry;

    switch (kind) {
    case MAP_KIND_ACTOR:
    case MAP_KIND_ACTOR_STATIC:
    case MAP_KIND_PART:
        x2_GameResLoadID(entry, (void **)&res, 0, 0);
        resources = (CdFileSetHeader *)res;
        actor = x2_XenoActorAlloc();
        record->body.actor = actor;
        actor->rsrc[XAct_Rsrc_MDL] = resources->pxy;
        actor->rsrc[XAct_Rsrc_TEX] = resources->txy;
        actor->rsrc[XAct_Rsrc_XHR] = resources->xhr;
        actor->rsrc[XAct_Rsrc_XAP] = resources->xap;
        actor->rsrc[XAct_Rsrc_EntryTableC] = resources->epf;
        while (x2_GameResLoadID(0x30041, (void **)&res, 0, 0) == -1) {
        }
        actor->rsrc[XAct_Rsrc_SlotTableB] = res;
        x2_XenoActorAllocMatrices(actor);
        x2_XenoActorSetBlendFrames(actor, 0.0f);
        x2_XenoActorSetMode(actor, 0);
        record->positionCoords[0] = actor->position.x;
        record->positionCoords[1] = actor->position.y;
        record->positionCoords[2] = actor->position.z;
        record->positionCoords[3] = actor->position.w;
        record->motion = 1;
        actor->kind = entry;
        actor->drawFlags |= 8;
        actor->moved = index;
        if (kind != MAP_KIND_PART) {
            record->body.motions = &x2_uwamonoStates[x2_uwamonoStateCountLeading()];
        }
        if (kind == MAP_KIND_ACTOR_STATIC) {
            record->body.motions->owner = index;
        }
        if (entry <= 0x6FFFF) {
            record->extent.x = actor->radius = 0.6f;
            record->extent.y = actor->height = 1.8f;
            record->searchMode = 0;
        } else {
            record->extent.x = actor->radius = 0.0f;
            record->searchMode = 2;
        }
        if ((unsigned int)(entry - 0x10000) < 0x4000) {
            record->form = 1.0f;
        } else {
            record->form = 5.0f;
        }
        if (kind == MAP_KIND_ACTOR) {
            state = record->body.motions;
            state->moveSpeed = 0.02f;
            state->pursuitSpeed = 0.04f;
            state->fanWidth = 1.0471976f;
            state->fanLength = 5.0f;
            state->owner = index;
            state->noticeRange = 0;
            state->threatTime = state->pauseTime = 20;
            state->threatCycle = state->pauseCycle = 4;
            state->area.x = -2.5f;
            state->area.z = 10.0f;
            state->areaSize = 3.0f;
            state->mode = 0;
            state->area.y = 0;
            state->row = row;
            state->flags = 0;
            if (row != -1) {
                keyRows = x2_uwamonoKeyRowTable;
                for (i = 0; i < 8; i++) {
                    state->setNumbers[i] = keyRows[row].bytes[i];
                }
            }
            for (i = 15; i >= 0; i--) {
                state->walk[i] = i;
            }
        }
        record->flags &= ~0x60000;
        record->effectId = 0x10000035;
        x2_XenoActorPushMatrix(actor);
        break;

    case MAP_KIND_MODEL_REQUEST:
        record->kind = MAP_KIND_MODEL;
        record->type = record->key;
        if (record->key == 12) {
            if (x2_gameWork.eventFlags[fourth] == 1) {
                record->kind = MAP_KIND_FREE;
                record->type = -1;
                return index;
            }
            switch (x2_uwamonoEventTable[fourth].type) {
            case 1:
                hitAction = x2_usableItemRecordGet(x2_uwamonoEventTable[fourth].id);
                arg = (x2_uwamonoRecords[x2_uwamonoCurrentIndex].form == 1.0f ? hitAction->mapModel[0]
                                                                        : hitAction->mapModel[1]) +
                      12;
                break;
            case 2:
                item = x2_accessoryRecordGet(x2_uwamonoEventTable[fourth].id);
                arg = (x2_uwamonoRecords[x2_uwamonoCurrentIndex].form == 1.0f ? item->mapModel[0] : item->mapModel[1]) + 12;
                break;
            case 3:
                x2_dataBoxSecretKeyRecordGet(x2_uwamonoEventTable[fourth].id);
                arg = 18;
                break;
            case 4:
                record8 = x2_dataBoxKeyItemRecordGet(x2_uwamonoEventTable[fourth].id);
                arg = (x2_uwamonoRecords[x2_uwamonoCurrentIndex].form == 1.0f ? record8->mapModel[0] : record8->mapModel[1]) +
                      12;
                break;
            default: arg = 12; break;
            }
            if (fifth != -1) {
                arg = fifth + 12;
            }
            record->eventRow = (short)fourth;
            record->type = arg;
        }
        record->key = -1;
        record->positionCoords[0] = record->positionCoords[1] = record->positionCoords[2] = 0.0f;
        record->positionCoords[3] = 1.0f;
        record->rotationCoords[0] = record->rotationCoords[1] = record->rotationCoords[2] = 0.0f;
        record->rotationCoords[3] = 1.0f;
        x2_uwamonoInitRecord((short)index);
        record->transform = &record->savedMatrix;
        break;

    case MAP_KIND_MODEL:
        if (entry == -1) {
            rotation.x = rotation.y = rotation.z = position.x = position.y = position.z = 0.0f;
        } else {
            x2_uwamonoObjectEntryPositionGet(&position, entry);
            x2_uwamonoObjectEntryAnglesGet(&rotation, entry);
        }
        record->positionCoords[0] = position.x;
        record->positionCoords[1] = position.y;
        record->positionCoords[2] = position.z;
        record->positionCoords[3] = position.w;
        record->rotationCoords[0] = rotation.x;
        record->rotationCoords[1] = rotation.y;
        record->rotationCoords[2] = rotation.z;
        record->rotationCoords[3] = rotation.w;
        x2_uwamonoInitRecord((short)index);
        if (entry != -1) {
            table = (UwamonoPose *)((unsigned char *)x2_mapObjectTable + x2_mapObjectTable->entryMatrixOffset) + entry;
            record->savedMatrix.copy = table->copy;
            record->transform = table;
            record->pose.copy = table->copy;
        } else {
            record->transform = &record->savedMatrix;
        }
        break;

    case MAP_KIND_EFFECT:
        rotation.x = rotation.y = rotation.z = position.x = position.y = position.z = 0.0f;
        record->positionCoords[0] = position.x;
        record->positionCoords[1] = position.y;
        record->positionCoords[2] = position.z;
        record->positionCoords[3] = position.w;
        record->rotationCoords[0] = rotation.x;
        record->rotationCoords[1] = rotation.y;
        record->rotationCoords[2] = rotation.z;
        record->rotationCoords[3] = rotation.w;
        record->flags = 2;
        record->searchMode = 0;
        x2_sefStartEffectKeyDefault(0, entry);
        record->handles[0] = x2_sefCreateEffectCf(entry, &record->position, 0);
        break;

    case MAP_KIND_FLAG:
        record->positionCoords[0] = record->positionCoords[1] = record->positionCoords[2] = 0.0f;
        record->positionCoords[3] = 1.0f;
        break;
    }

    record->state = 0;
    return index;
}

/* Native "setLocater": id, x1, y1, z1, x2, y2, z2 (percent), type, angle1, angle2 (degrees): creates
 * two mover records (MAP_KIND_MOVER) at the two points, linked to each other, with ids id and id + 1. When
 * arguments 3, 4, 6 and 7 are omitted the points are the pose table rows of keys x1 and x2. */
int x2_runtimeSetLocater(SbThread *thread) {
    int index[2];
    int entry[2];
    UwamonoPathPoint position[2];
    int i;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 10) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    if (x2_vmArgTagIsZero(thread, 3) != 0 && x2_vmArgTagIsZero(thread, 4) != 0 && x2_vmArgTagIsZero(thread, 6) != 0 &&
        x2_vmArgTagIsZero(thread, 7) != 0) {
        entry[0] = x2_uwamonoFindEntry(x2_vmArgGet(thread, 2));
        entry[1] = x2_uwamonoFindEntry(x2_vmArgGet(thread, 5));
        for (i = 0; i < 2; i++) {
            position[i].coords[0] = x2_uwamonoEntries[entry[i]].x;
            position[i].coords[1] = x2_uwamonoEntries[entry[i]].y;
            position[i].coords[2] = x2_uwamonoEntries[entry[i]].z;
            position[i].coords[3] = 1.0f;
        }
    } else {
        for (i = 0; i < 2; i++) {
            position[i].coords[0] = (float)x2_vmArgGet(thread, i * 3 + 2) / 100.0f;
            position[i].coords[1] = (float)x2_vmArgGet(thread, i * 3 + 3) / 100.0f;
            position[i].coords[2] = (float)x2_vmArgGet(thread, i * 3 + 4) / 100.0f;
            position[i].coords[3] = 1.0f;
        }
    }
    for (i = 0; i < 2; i++) {
        index[i] = x2_uwamonoCountLeadingInUse();
        x2_uwamonoRecords[index[i]].kind = MAP_KIND_MOVER;
        x2_uwamonoRecords[index[i]].positionCoords[0] = position[i].coords[0];
        x2_uwamonoRecords[index[i]].positionCoords[1] = position[i].coords[1];
        x2_uwamonoRecords[index[i]].positionCoords[2] = position[i].coords[2];
        x2_uwamonoRecords[index[i]].positionCoords[3] = position[i].coords[3];
        x2_uwamonoRecords[index[i]].turnFromCoords[0] = (float)x2_vmArgGet(thread, 9) / 100.0f / 180.0f * 3.1415927f;
        x2_uwamonoRecords[index[i]].turnToCoords[0] = (float)x2_vmArgGet(thread, 10) / 100.0f / 180.0f * 3.1415927f;
        x2_uwamonoRecords[index[i]].extent.y = 1.0f;
    }
    x2_uwamonoRecords[index[0]].partnerLink = index[1];
    x2_uwamonoRecords[index[1]].partnerLink = index[0];
    x2_uwamonoRecords[index[0]].id = x2_vmArgGet(thread, 1);
    x2_uwamonoRecords[index[1]].id = x2_vmArgGet(thread, 1) + 1;
    x2_uwamonoRecords[index[0]].searchShape = x2_vmArgGet(thread, 8);
    x2_uwamonoRecords[index[1]].searchShape = 10;
    return 1;
}

int x2_runtimeSetLastDan(void) {
    x2_gifStateStartWhiteShake(uwamonoSlotTable[x2_uwamonoCurrentIndex].body.actor);
    return 1;
}

/* Native "setPlayer": scripted, frameScale, radius, five movement parameters, climbFrames, rate,
 * scale, [child]. An omitted value keeps the current one; scripted 1 sets CONTROL_SCRIPTED and wakes
 * the current record's actor, another value clears it and stops the actor; a child key attaches that
 * record's actor to joint 0x4D, a negative key releases it. */
int x2_runtimeSetPlayer(SbThread *thread) {
    struct XenoActor *actor = x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor;
    int childKey;
    int childIndex;

    if (x2_VM_PLUGIN_CNT_GET(thread) < 5) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    if (x2_vmArgTagIsZero(thread, 1) == 0) {
        if (x2_vmArgGet(thread, 1) == 1) {
            x2_gameWork.control |= CONTROL_SCRIPTED;
            x2_XenoActorSetBlendFrames(actor, 4.0f);
            x2_XenoActorSetBlendLocal(actor);
            x2_XenoActorSetMode(actor, 0);
        } else {
            x2_gameWork.control &= ~CONTROL_SCRIPTED;
            x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->collision.flags |= 0x1000;
            if (actor->mode < 3 || actor->mode > 5) {
                x2_XenoActorSetBlendLocal(actor);
                x2_uwamonoSetMotion(x2_uwamonoCurrentIndex, 0, 1.0f);
            }
        }
    }
    x2_gameWork.frameScale =
        x2_vmArgTagIsZero(thread, 2) != 0 ? x2_gameWork.frameScale : (float)x2_vmArgGet(thread, 2) / 100.0f / 100000.0f;
    x2_uwamonoRecords[x2_uwamonoCurrentIndex].extent.x = x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->radius =
        x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->collision.radius =
            x2_vmArgTagIsZero(thread, 3) != 0 ? x2_uwamonoRecords[x2_uwamonoCurrentIndex].extent.x
                                           : (float)x2_vmArgGet(thread, 3) / 100.0f;
    x2_gameWork.playerParams[0][0] =
        x2_vmArgTagIsZero(thread, 4) != 0 ? x2_gameWork.playerParams[0][0] : (float)x2_vmArgGet(thread, 4) / 100.0f;
    x2_gameWork.playerParams[1][0] =
        x2_vmArgTagIsZero(thread, 5) != 0 ? x2_gameWork.playerParams[1][0] : (float)x2_vmArgGet(thread, 5) / 100.0f;
    x2_gameWork.playerParams[2][0] =
        x2_vmArgTagIsZero(thread, 6) != 0 ? x2_gameWork.playerParams[2][0] : (float)x2_vmArgGet(thread, 6) / 100.0f;
    x2_gameWork.playerParams[3][0] =
        x2_vmArgTagIsZero(thread, 7) != 0 ? x2_gameWork.playerParams[3][0] : (float)x2_vmArgGet(thread, 7) / 100.0f;
    x2_gameWork.playerParams[4][0] =
        x2_vmArgTagIsZero(thread, 8) != 0 ? x2_gameWork.playerParams[4][0] : (float)x2_vmArgGet(thread, 8) / 100.0f;
    x2_gameWork.climbFrames = x2_vmArgTagIsZero(thread, 9) != 0 ? x2_gameWork.climbFrames : x2_vmArgGet(thread, 9);
    x2_gameWork.gravity = x2_vmArgTagIsZero(thread, 10) != 0 ? x2_gameWork.gravity : (float)x2_vmArgGet(thread, 10) / 10000.0f;
    x2_gameWork.bounceDivisor =
        x2_vmArgTagIsZero(thread, 11) != 0 ? x2_gameWork.bounceDivisor : (float)x2_vmArgGet(thread, 11) / 100.0f;
    if (x2_vmArgTagIsZero(thread, 12) == 0) {
        childKey = x2_vmArgGet(thread, 12);
        childIndex = x2_uwamonoFindIndexByShortKey((short)(childKey >= 0 ? childKey : -childKey));
        if (childIndex == -1) {
            return 1;
        }
        if (childKey >= 0) {
            x2_XenoActorAttachChildToJoint(x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor,
                                           x2_uwamonoRecords[childIndex].body.actor, 0x4D);
        } else {
            x2_XenoActorReleaseChild(x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor,
                                     x2_uwamonoRecords[childIndex].body.actor);
        }
    }
    return 1;
}

/* Debug pad state defined in src/main/uwamono_event_check.c. */
extern int x2_padDebugSector;
extern int x2_padDebugCount;

/* Natives used by runtimeItem (defined elsewhere) and the library compare helpers it calls. */
/* Text default and digit buffer: this file's own data at 0x0069D220 and the rodata run at 0x00689700. */
extern char x2_runtimeItemEmptyText[];
extern char x2_itemPickupMessageBuffer[];

/* runtimeItem writes its digits into this buffer. */
/* EUC-JP text "00" (two digits written in place) then the rest of the 32-byte buffer, zero-filled. */
/* JP: を00個手に入れた！
 * EN: (after the item name) x00 obtained! */
char x2_itemObtainedCountText[32] = X2_TEXT_ARRAY(X2_TEXT_MAIN_ITEM_OBTAINED_COUNT_TEXT);

int x2_runtimeItem(SbThread *thread) {
    int kind;
    int target;
    int count;
    int flag;
    int steps;
    char *text;
    char *digits;
    char *dest;
    char buf[256];

    steps = 0;
    digits = x2_itemObtainedCountText;
    text = x2_runtimeItemEmptyText;
    if (x2_VM_PLUGIN_CNT_GET(thread) < 3) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    kind = x2_vmArgGet(thread, 1);
    target = x2_vmArgGet(thread, 2);
    count = x2_vmArgTagIsZero(thread, 3) == 0 ? x2_vmArgGet(thread, 3) : 0;
    flag = x2_vmArgTagIsZero(thread, 4) == 0 ? (signed char)x2_vmArgGet(thread, 4) : 0;
    switch (kind) {
    case 1:
        text = x2_hitActionTextGet(target, 0);
        if (count > 0) {
            for (steps = 0; steps < count; steps++) {
                x2_dataBoxIncCategory1(target);
            }
        } else {
            for (steps = 0; steps < __builtin_fabs(count); steps++) {
                x2_dataBoxDecCategory1(target);
            }
        }
        steps = x2_dataBoxChkCategory1(target);
        break;
    case 2:
        text = x2_itemTextGet(target, 0);
        if (count > 0) {
            for (steps = 0; steps < count; steps++) {
                x2_dataBoxIncCategory2(target);
            }
        } else {
            for (steps = 0; steps < __builtin_fabs(count); steps++) {
                x2_dataBoxDecCategory2(target);
            }
        }
        steps = x2_dataBoxChkCategory2(target);
        break;
    case 3:
        text = x2_dataBoxCategory4TextGet(target, 0);
        if (count > 0) {
            for (steps = 0; steps < count; steps++) {
                x2_dataBoxIncCategory4(target);
            }
        } else {
            for (steps = 0; steps < __builtin_fabs(count); steps++) {
                x2_dataBoxDecCategory4(target);
            }
        }
        steps = x2_dataBoxChkCategory4(target);
        break;
    case 4:
        text = x2_dataBoxCategory3TextGet(target, 0);
        if (count > 0) {
            for (steps = 0; steps < count; steps++) {
                x2_dataBoxIncCategory3(target);
            }
        } else {
            for (steps = 0; steps < __builtin_fabs(count); steps++) {
                x2_dataBoxDecCategory3(target);
            }
        }
        x2_selectionKeyItemBitsFill();
        steps = x2_dataBoxChkCategory3(target);
        break;
    case 5: x2_slotPairSet(target); break;
    case 6: x2_dataSkillLearnSet(3, target); break;
    case 7: x2_battleSlotMarkSet(2, target); break;
    case 8: x2_dataEtherLearnSet(target, 63); break;
    }
    if (flag == 1) {
        dest = x2_itemPickupMessageBuffer;
        digits[2] = count / 10 + '0';
        digits[3] = count % 10 + '0';
        strcpy(buf, text);
        strcat(buf, digits);
        strcpy(dest, buf);
        x2_cursorBufferDeactivateCurrent();
        x2_cursorBufferPush(dest);
    }
    return steps;
}

/* Native "TimeAttack": argument 1 is the kind, argument 2 the value (-1 when omitted).  Kind 0 opens
   the message panel and stores the kind and the value; kind 1 clears the panel and stores the kind
   with value 0; kind 2 stores the kind; kind 3 stores 0 as the kind; kind 4 returns -1 when the stored
   kind is 1, else the stored value.  Kinds 0 to 3 return the value, -1 or the stored value as the
   case reads; any other kind returns -1. */
int x2_runtimeTimeAttack(SbThread *thread) {
    int kind;
    int value;
    int result;

    result = -1;
    if (x2_VM_PLUGIN_CNT_GET(thread) <= 0) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    kind = x2_vmArgGet(thread, 1);
    if (x2_vmArgTagIsZero(thread, 2) == 0) {
        value = x2_vmArgGet(thread, 2);
    } else {
        value = -1;
    }
    switch (kind) {
    case 0:
        x2_msgPanelOpen();
        x2_gameWork.panelMode = kind;
        x2_gameWork.panelValue = value;
        result = value;
        break;
    case 1:
        result = -1;
        x2_msgPanelClear();
        x2_gameWork.panelMode = kind;
        x2_gameWork.panelValue = 0;
        break;
    case 2:
        x2_gameWork.panelMode = kind;
        result = x2_gameWork.panelValue;
        break;
    case 3:
        x2_gameWork.panelMode = 0;
        result = x2_gameWork.panelValue;
        break;
    case 4:
        if (x2_gameWork.panelMode == 1) {
            result = -1;
        } else {
            result = x2_gameWork.panelValue;
        }
        break;
    }
    return result;
}

/* Native "GetAnalogR": argument 1 selects the mode.  Mode 0 clears padDebugSector and
   padDebugCount and returns 0; mode 4 returns padDebugCount; any other mode returns -1. */
int x2_runtimeGetAnalogR(SbThread *thread) {
    int result;

    result = -1;
    if (x2_VM_PLUGIN_CNT_GET(thread) <= 0) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    switch (x2_vmArgGet(thread, 1)) {
    case 0:
        x2_padDebugSector = 0;
        x2_padDebugCount = 0;
        result = 0;
        break;
    case 4: result = x2_padDebugCount; break;
    }
    return result;
}

char x2_runtimeItemEmptyText[8] = {0};
char x2_runtimeNativeNameBgm[8] = "bgm";
char x2_runtimeNativeNameNextBgm[8] = "nextBgm";
char x2_runtimeNativeNameBgmFade[8] = "bgmFade";
char x2_runtimeNativeNameBgmse[8] = "bgmse";
char x2_runtimeNativeNameSeVol[8] = "seVol";
char x2_runtimeNativeNameSePos[8] = "sePos";
char x2_runtimeNativeNameSe[8] = "se";
char x2_runtimeNativeNameAdxplay[8] = "adxplay";
char x2_runtimeNativeNameAdxload[8] = "adxload";
char x2_runtimeNativeNameAdx[8] = "adx";
char x2_runtimeNativeNameMpeg2[8] = "mpeg2";
char x2_runtimeNativeNameSystem[8] = "System";
char x2_runtimeNativeNameSetItai[8] = "setItai";
char x2_runtimeNativeNameSetFog[8] = "setFog";
char x2_runtimeNativeNameGetFlag[8] = "getFlag";
char x2_runtimeNativeNameSetFlag[8] = "setFlag";
char x2_runtimeNativeNameFade[8] = "Fade";
char x2_runtimeNativeNameJumpCF[8] = "jumpCF";
char x2_runtimeNativeNameMessage[8] = "message";
char x2_runtimeNativeNameItem[8] = "Item";
void x2_uwamonoSetRoboMode(signed char id);

extern int x2_uwamonoEventIds[];

/* A bit of XenoActor.drawFlags (defined in src/main/xenoActor.c, not in a header). */
#define XENO_DRAW_COLOR 0x1 /* apply the color block: set by setFog after it writes fogDist/fogColor */

#define NULL ((void *)0)

/* Native "progEffect": argument 2 is the frame count.  Without argument 1 the first
   argument of sefProgressEffect is 0; with it, argument 2 is also read as a key
   and the effect handle (uwamonoRecords[...].handles[0]) of the record found by uwamonoFindIndexByShortKey supplies it.
   Original behaviour, kept as coded: the key is argument 2 (the frame count), not argument 1. */
int x2_runtimeProgEffect(SbThread *call) {
    int frames;
    int lookupKey;
    int lookupIndex;

    if (x2_VM_PLUGIN_CNT_GET(call) < 2) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    frames = x2_vmArgGet(call, 2);
    if (x2_vmArgTagIsZero(call, 1) != 0) {
        x2_sefProgressEffect(0, (float)frames);
    } else {
        lookupKey = x2_vmArgGet(call, 2);
        lookupIndex = x2_uwamonoFindIndexByShortKey((short)lookupKey);
        /* The key is the frame count, so it mostly finds no record. The original then read the handle from the record
         * before the table: bytes of ladderSlots, which hold zero unless the map has ladders. No record gives the same
         * zero handle here, which advances every effect. */
        x2_sefProgressEffect(lookupIndex < 0 ? 0 : x2_uwamonoRecords[lookupIndex].handles[0], (float)frames);
    }
    return 1;
}

int x2_changeRobo(SbThread *call) {
    int id;

    if (x2_VM_PLUGIN_CNT_GET(call) != 1) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    id = x2_vmArgGet(call, 1);
    x2_uwamonoSetRoboMode(id);
    return 1;
}

/* Called by changeRobo with the robo id.  Works on uwamonoRecords[uwamonoCurrentIndex]:
   returns early when the record's form already matches the id (1.0 for 0, 5.0 for 1);
   otherwise it starts a player model change (event 1) with timer 30, with no state
   (eventState/eventStateArg -1), sets CONTROL_SCRIPTED and calls fadeStartOut(0). */
void x2_uwamonoSetRoboMode(signed char id) {
    UwamonoRecord *record = &x2_uwamonoRecords[x2_uwamonoCurrentIndex];

    if (record->form == 1.0f) {
        if (id == 0) {
            return;
        }
    }
    if (record->form == 5.0f) {
        if (id == 1) {
            return;
        }
    }
    record->eventState = -1;
    record->eventTimer = 30;
    x2_gameWork.control |= CONTROL_SCRIPTED;
    record->event = 1;
    record->eventStateArg = -1;
    x2_fadeStartOut(0);
}

/* Native "setElevator": argument 1 is a record key, arguments 2 and 3 are the
   elevator motion and its argument stored in that record. */
int x2_runtimeSetElevator(SbThread *call) {
    int key;
    int index;
    int elevatorMotion;
    int elevatorArg;

    if (x2_VM_PLUGIN_CNT_GET(call) != 3) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    key = x2_vmArgGet(call, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    elevatorMotion = x2_vmArgGet(call, 2);
    elevatorArg = x2_vmArgGet(call, 3);
    x2_uwamonoRecords[index].elevatorMotion = elevatorMotion;
    x2_uwamonoRecords[index].elevatorArg = elevatorArg;
    return 1;
}

/* Native "message": argument 1 is an index into uwamonoEventIds and argument 2 the int stored there. */
int x2_runtimeMessage(SbThread *call) {
    int index;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(call) != 2) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    index = x2_vmArgGet(call, 1);
    value = x2_vmArgGet(call, 2);
    x2_uwamonoEventIds[index] = value;
    return 1;
}

/* Native "mapChange": argument 1 is the id that mapResourceSwitch makes the current one, with mode 1. */
int x2_runtimeMapChange(SbThread *call) {
    int id;

    if (x2_VM_PLUGIN_CNT_GET(call) != 1) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    id = x2_vmArgGet(call, 1);
    /* PORT: the debug action x2.map gives the map the place loads in place of its first one, as the original debug
     * menu's map change did, to see the maps no place loads. */
    id = x2_debug_map_swap(id);
    x2_mapResourceSwitch(id, 1);
    return 1;
}

/* Native "Fade": arguments 1 to 4 are red, green, blue and alpha, argument 5 the frame count,
   in the order fadeStartColorAlpha takes them. */
int x2_runtimeFade(SbThread *call) {
    int frames;
    int red;
    int green;
    int blue;
    int alpha;

    if (x2_VM_PLUGIN_CNT_GET(call) != 5) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    red = x2_vmArgGet(call, 1);
    green = x2_vmArgGet(call, 2);
    blue = x2_vmArgGet(call, 3);
    alpha = x2_vmArgGet(call, 4);
    frames = x2_vmArgGet(call, 5);
    x2_fadeStartColorAlpha(frames, (float)red, (float)green, (float)blue, (float)alpha);
    return 1;
}

/* Native "jumpCF": arguments 1 and 2 are the state and its argument (default -1) for a
   deferred state change, argument 3 a mode (default 1) and argument 4 the timer
   (default 30), passed on to uwamonoSetTransition.  Does nothing while a state change
   is already pending on the current record. */
int x2_runtimeJumpCf(SbThread *call) {
    UwamonoRecord *record = &x2_uwamonoRecords[x2_uwamonoCurrentIndex];
    int state;
    int stateArg;
    signed char mode;

    if (x2_VM_PLUGIN_CNT_GET(call) < 2) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    if (record->eventTimer != -1 && record->event == 0) {
        return 1;
    }
    state = x2_vmArgGet(call, 1);
    if (x2_vmArgTagIsZero(call, 2) == 0) {
        stateArg = x2_vmArgGet(call, 2);
    } else {
        stateArg = -1;
    }
    if (x2_vmArgTagIsZero(call, 3) == 0) {
        mode = (signed char)x2_vmArgGet(call, 3);
    } else {
        mode = 1;
    }
    x2_uwamonoSetTransition(mode, state, stateArg, x2_vmArgTagIsZero(call, 4) != 0 ? 30 : x2_vmArgGet(call, 4));
    return 1;
}

/* Called by runtimeJumpCf (jumpCF) with a mode (default 1), a state and its argument
   and a timer (default 30) from the script.  Queues a deferred state change (event 0)
   on the current uwamono record: eventState, eventStateArg and eventTimer take the
   values.  Sets gameWork.control bit 0x10000 for mode 1; otherwise clears it and,
   while uwamonoLadderState.state is 0, starts motion 0 on the current record.  When
   gameWork.control bit 0x100000 is clear and timer is nonzero, fades out over timer
   frames.  When timer is zero the state change runs at once: the event becomes -1
   (none) and gameWork.nextMap and gameWork.entryKey take the record's eventState and eventStateArg. */
void x2_uwamonoSetTransition(signed char mode, int state, int stateArg, int timer) {
    UwamonoRecord *record = &x2_uwamonoRecords[x2_uwamonoCurrentIndex];

    x2_gameWork.control |= 0x20000000 | CONTROL_SCRIPTED;
    record->eventState = state;
    record->eventStateArg = stateArg;
    record->eventTimer = timer;
    record->event = 0;

    if (mode == 1) {
        x2_gameWork.control |= 0x10000;
    } else {
        x2_gameWork.control &= ~0x10000;
        if (x2_uwamonoLadderState.state == 0) {
            x2_uwamonoSetMotion(x2_uwamonoCurrentIndex, 0, 1.0f);
        }
    }

    if (!(x2_gameWork.control & 0x100000)) {
        if (timer != 0) {
            x2_fadeStartOut(timer);
        }
    }
    if (timer == 0) {
        record->event = -1;
        x2_gameWork.nextMap = record->eventState;
        x2_gameWork.entryKey = record->eventStateArg;
    }
}

/* Native "setFlag": argument 1 is the bit offset, argument 2 the bit count
   (1 when absent) and argument 3 the value, as the xglFlagsSet parameters. */
int x2_runtimeSetFlag(SbThread *call) {
    int bitCount;
    int bitOffset;
    int flagValue;

    if (x2_VM_PLUGIN_CNT_GET(call) != 3) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    bitCount = 1;
    bitOffset = x2_vmArgGet(call, 1);
    if (x2_vmArgTagIsZero(call, 2) == 0) {
        bitCount = x2_vmArgGet(call, 2);
    }
    flagValue = x2_vmArgGet(call, 3);
    x2_xglFlagsSet(bitOffset, bitCount, flagValue);
    return 1;
}

/* Native "getFlag": argument 1 is the bit offset, argument 2 the bit count
   (1 when absent), as the xglFlagsGet parameters.  Returns the flag value,
   not 1. */
int x2_runtimeGetFlag(SbThread *call) {
    int bitOffset;
    int bitCount;

    if (x2_VM_PLUGIN_CNT_GET(call) != 2) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    bitOffset = x2_vmArgGet(call, 1);
    if (x2_vmArgTagIsZero(call, 2) != 0) {
        bitCount = 1;
    } else {
        bitCount = x2_vmArgGet(call, 2);
    }
    return x2_xglFlagsGet(bitOffset, bitCount);
}

/* Native "setFog": argument 1 is a uwamono key, -1 or -2 for every slot (-1 also stores
   the fog in gameWork); arguments 2-5 are the fog distances in hundredths (near, far,
   min, max for nmlModelSetFogDist) and 6-8 the fog color, written to each slot's actor,
   whose drawFlags gets XENO_DRAW_COLOR (0x1, xenoActor.c).  A single key sets no
   actor: the range ends at the found index itself (end = first). */
int x2_runtimeSetMapFog(SbThread *call) {
    int key;
    int first;
    int end;
    int index;
    /* Declared live before the loop and assigned after the slot test: the
       original loads the slot's actor into $2 for the test and copies it to
       $16 for the stores (one variable assigned in the test loads $16 directly). */
    struct XenoActor *actor = NULL;

    if (x2_VM_PLUGIN_CNT_GET(call) != 8) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    key = x2_vmArgGet(call, 1);
    if (key == -1) {
        x2_gameWork.fogDist.x = (float)x2_vmArgGet(call, 2) / 100.0f;
        x2_gameWork.fogDist.y = (float)x2_vmArgGet(call, 3) / 100.0f;
        x2_gameWork.fogDist.z = (float)x2_vmArgGet(call, 4) / 100.0f;
        x2_gameWork.fogDist.w = (float)x2_vmArgGet(call, 5) / 100.0f;
        x2_gameWork.fogColor.x = (float)x2_vmArgGet(call, 6);
        x2_gameWork.fogColor.y = (float)x2_vmArgGet(call, 7);
        x2_gameWork.fogColor.z = (float)x2_vmArgGet(call, 8);
    }
    if (key == -1 || key == -2) {
        first = 0;
        end = MAP_RECORD_COUNT;
    } else {
        /* The original ends the range at the found index itself (end = first, not
           first + 1 as in setItai), so a single key sets no slot's fog; kept as compiled. */
        first = x2_uwamonoFindIndexByShortKey((short)key);
        end = first;
    }
    for (index = first; index < end; index++) {
        if (x2_uwamonoRecords[index].body.actor != NULL) {
            actor = x2_uwamonoRecords[index].body.actor;
            actor->fogDist.x = (float)x2_vmArgGet(call, 2) / 100.0f;
            actor->fogDist.y = (float)x2_vmArgGet(call, 3) / 100.0f;
            actor->fogDist.z = (float)x2_vmArgGet(call, 4) / 100.0f;
            actor->fogDist.w = (float)x2_vmArgGet(call, 5) / 100.0f;
            actor->fogColor.x = (float)x2_vmArgGet(call, 6);
            actor->fogColor.y = (float)x2_vmArgGet(call, 7);
            actor->fogColor.z = (float)x2_vmArgGet(call, 8);
            actor->drawFlags |= XENO_DRAW_COLOR;
        }
    }
    return 1;
}

int x2_setMapColor(SbThread *call) {
    if (x2_VM_PLUGIN_CNT_GET(call) != 3) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    x2_gameWork.mapColor.x = (float)x2_vmArgGet(call, 1) / 255.0f;
    x2_gameWork.mapColor.y = (float)x2_vmArgGet(call, 2) / 255.0f;
    x2_gameWork.mapColor.z = (float)x2_vmArgGet(call, 3) / 255.0f;
    return 1;
}

/* Native "setItai", up to 10 arguments: argument 2 (default 1) goes to gameWork.shadowCasterMode;
   argument 3 is a uwamono key (every record when absent or negative).  For each live
   record with an actor, arguments 4/5 set/clear drawFlags bits, 6/7 set/clear
   renderFlags bits, 8 is a percentage for modeValue4 and 9 fills the first free (0xFF)
   colorIndex entry.  Argument 10 sets or clears gameWork.control bit 0x200000. */
int x2_runtimeSetItai(SbThread *call) {
    int first;
    int end;
    int index;
    int entry;

    if (x2_VM_PLUGIN_CNT_GET(call) > 10) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    x2_gameWork.shadowCasterMode = x2_vmArgTagIsZero(call, 2) != 0 ? 1 : x2_vmArgGet(call, 2);
    first = 0;
    end = MAP_RECORD_COUNT;
    if (x2_vmArgTagIsZero(call, 3) == 0 && x2_vmArgGet(call, 3) >= 0) {
        first = x2_uwamonoFindIndexByShortKey((short)x2_vmArgGet(call, 3));
        /* A key without a record leaves the range empty: the control bit below is still set. */
        end = first < 0 ? first : first + 1;
    }
    for (index = first; index < end; index++) {
        if (x2_uwamonoRecords[index].kind != MAP_KIND_FREE && x2_uwamonoRecords[index].body.actor != NULL) {
            if (x2_vmArgTagIsZero(call, 4) == 0) {
                x2_uwamonoRecords[index].body.actor->drawFlags |= x2_vmArgGet(call, 4);
            }
            if (x2_vmArgTagIsZero(call, 5) == 0) {
                x2_uwamonoRecords[index].body.actor->drawFlags &= ~x2_vmArgGet(call, 5);
            }
            if (x2_vmArgTagIsZero(call, 6) == 0) {
                x2_uwamonoRecords[index].body.actor->renderFlags |= x2_vmArgGet(call, 6);
            }
            if (x2_vmArgTagIsZero(call, 7) == 0) {
                x2_uwamonoRecords[index].body.actor->renderFlags &= ~x2_vmArgGet(call, 7);
            }
            if (x2_vmArgTagIsZero(call, 8) == 0) {
                x2_uwamonoRecords[index].body.actor->modeValue4 = (float)x2_vmArgGet(call, 8) / 100.0f;
            }
            if (x2_vmArgTagIsZero(call, 9) == 0) {
                for (entry = 0; entry < 16; entry++) {
                    if (x2_uwamonoRecords[index].body.actor->colorIndex[entry] == 0xFF) {
                        x2_uwamonoRecords[index].body.actor->colorIndex[entry] = x2_vmArgGet(call, 9);
                        break;
                    }
                }
            }
        }
    }
    if (x2_vmArgTagIsZero(call, 10) == 0) {
        if (x2_vmArgGet(call, 10) != 0) {
            x2_gameWork.control |= 0x200000;
        } else {
            x2_gameWork.control &= ~0x200000;
        }
    }
    return 1;
}

/* Native "setLight", 8 arguments: argument 1 selects one of 16 light sets in gameWork,
   argument 2 the light type (0 ambient color, 1-3 a direction and color, 4 a direction
   and a value), arguments 3-5 a color out of 256 and 6-8 a direction out of 100.  A
   lone argument 3 gives a gray light color; type 4 without 6-8 disables the direction
   (w 0) and without 3-5 takes the value 0.2. */
int x2_runtimeSetMapLight(SbThread *call) {
    Vector4 direction;
    Vector4 color;
    int light;
    int type;

    if (x2_VM_PLUGIN_CNT_GET(call) != 8) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    light = x2_vmArgGet(call, 1);
    type = x2_vmArgGet(call, 2);
    color.x = (float)x2_vmArgGet(call, 3) / 256.0f;
    color.y = (float)x2_vmArgGet(call, 4) / 256.0f;
    color.z = (float)x2_vmArgGet(call, 5) / 256.0f;
    direction.x = (float)x2_vmArgGet(call, 6) / 100.0f;
    direction.y = (float)x2_vmArgGet(call, 7) / 100.0f;
    direction.z = (float)x2_vmArgGet(call, 8) / 100.0f;
    switch (type) {
    case 0:
        x2_gameWork.lights.ambient[light][0] = color.x;
        x2_gameWork.lights.ambient[light][1] = color.y;
        x2_gameWork.lights.ambient[light][2] = color.z;
        break;
    case 1:
    case 2:
    case 3:
        x2_xglVectorNormal(&direction, &direction);
        x2_gameWork.lights.direction[light][type - 1][0] = direction.x;
        x2_gameWork.lights.direction[light][type - 1][1] = direction.y;
        x2_gameWork.lights.direction[light][type - 1][2] = direction.z;
        x2_gameWork.lights.direction[light][type - 1][3] = 1.0f;
        if (x2_vmArgTagIsZero(call, 3) == 0 && x2_vmArgTagIsZero(call, 4) != 0 && x2_vmArgTagIsZero(call, 5) != 0) {
            x2_gameWork.lights.color[light][type - 1][0] = color.x;
            x2_gameWork.lights.color[light][type - 1][1] = color.x;
            x2_gameWork.lights.color[light][type - 1][2] = color.x;
            x2_gameWork.lights.color[light][type - 1][3] = 1.0f;
        } else {
            x2_gameWork.lights.color[light][type - 1][0] = color.x;
            x2_gameWork.lights.color[light][type - 1][1] = color.y;
            x2_gameWork.lights.color[light][type - 1][2] = color.z;
            x2_gameWork.lights.color[light][type - 1][3] = 1.0f;
        }
        break;
    case 4:
        if (x2_vmArgTagIsZero(call, 6) != 0 && x2_vmArgTagIsZero(call, 7) != 0 && x2_vmArgTagIsZero(call, 8) != 0) {
            x2_gameWork.lights.type4Direction[light][3] = 0.0f;
        } else {
            x2_xglVectorNormal(&direction, &direction);
            x2_gameWork.lights.type4Direction[light][0] = direction.x;
            x2_gameWork.lights.type4Direction[light][1] = direction.y;
            x2_gameWork.lights.type4Direction[light][2] = direction.z;
            x2_gameWork.lights.type4Direction[light][3] = 1.0f;
        }
        if (x2_vmArgTagIsZero(call, 3) != 0 && x2_vmArgTagIsZero(call, 4) != 0 && x2_vmArgTagIsZero(call, 5) != 0) {
            x2_gameWork.lights.type4Value[light] = 0.2f;
        } else {
            x2_gameWork.lights.type4Value[light] = color.x;
        }
        break;
    }
    return 1;
}

/* Native "System": argument 1 selects one of several gameWork.control bits to set or
   clear; out of range (or missing) values are ignored.  Always returns 1 once the
   argument count check passes. */
int x2_runtimeSystem(SbThread *call) {
    int flagId;

    if (x2_VM_PLUGIN_CNT_GET(call) <= 0) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    flagId = x2_vmArgGet(call, 1);
    switch (flagId) {
    case 0: x2_gameWork.control |= 0x08000000; break;
    case 1: x2_gameWork.control |= 0x00080000; break;
    case 2: x2_gameWork.control &= ~0x00080000; break;
    case 3: break;
    case 4: x2_gameWork.control |= 0x00800000; break;
    case 5: x2_gameWork.control |= 0x20000000; break;
    case 6: x2_gameWork.control &= ~0x20000000; break;
    case 7: x2_gameWork.control |= 0x40000000; break;
    case 8: x2_gameWork.control &= ~0x40000000; break;
    case 9: x2_gameWork.control &= ~0x00100000; break;
    case 10: x2_gameWork.control |= 0x00100000; break;
    }
    return 1;
}

const char x2_runtimeNativeNameSetMapColor[16] = "setMapColor";

const char x2_runtimeNativeNameVibration[16] = "Vibration";

const char x2_runtimeNativeNameBgmsePos[16] = "bgmsePos";

const char x2_runtimeNativeNameSetLight[16] = "setLight";

const char x2_runtimeNativeNameMapChange[16] = "mapChange";

const char x2_runtimeNativeNameChangeRobo[16] = "changeRobo";

const char x2_runtimeNativeNameProgEffect[16] = "progEffect";

const char x2_runtimeNativeNameGetAnalogR[16] = "GetAnalogR";

const char x2_runtimeNativeNameTimeAttack[16] = "TimeAttack";

const char x2_runtimeNativeNameSetPlayer[16] = "setPlayer";

const char x2_runtimeNativeNameSetLastDan[16] = "setLastDan";

const char x2_runtimeNativeNameSetElevator[16] = "setElevator";

const char x2_runtimeNativeNameSetLocater[16] = "setLocater";

const char x2_runtimeNativeNameSetNumber[16] = "setNumber";

int x2_mpeg2(SbThread *call) {
    int handle;
    char *result;

    handle = x2_vmArgGet(call, 1);
    result = x2_vmKeyedEntryGet(call, handle);
    x2_GameMpeg2Play(result);
    return 1;
}

int x2_adx(SbThread *call) {
    int handle;
    char *result;

    x2_soundSlotSetVolume(0, -1, 0);
    handle = x2_vmArgGet(call, 1);
    result = x2_vmKeyedEntryGet(call, handle);
    x2_adxSetSlotFile(0, result);
    return 1;
}

int x2_adxLoad(SbThread *call) {
    int handle;
    char *fileName;

    x2_soundSlotSetPause(0, 1);
    x2_soundSlotSetVolume(0, -1, 0);
    handle = x2_vmArgGet(call, 1);
    fileName = x2_vmKeyedEntryGet(call, handle);
    x2_adxSetSlotFile(0, fileName);
    return 1;
}

int x2_adxPlay(void) {
    x2_soundSlotSetPause(0, 0);
    return 1;
}

/* Native "se" (its name pointer is at 0x3e6f00).  Argument 1 is the voice; argument 2 the
   volume, read from soundCtrl.voice_level (the byte seVol writes) when absent; argument 3 the pan, 0x40 when
   absent.  A volume above 0 calls seVoiceStart with the same three values sePos uses;
   otherwise seVoiceStop is called with the voice. */
int x2_runtimeSe(SbThread *call) {
    int voice;
    int volume;
    int pan;

    voice = x2_vmArgGet(call, 1);
    if (x2_vmArgTagIsZero(call, 2) != 0) {
        volume = x2_soundCtrl.voice_level;
    } else {
        volume = x2_vmArgGet(call, 2);
    }
    if (x2_vmArgTagIsZero(call, 3) == 0) {
        pan = x2_vmArgGet(call, 3);
    } else {
        pan = 0x40;
    }
    if (volume > 0) {
        x2_seVoiceStart(voice, volume, pan);
    } else {
        x2_seVoiceStop(voice);
    }
    return 1;
}

int x2_seVol(SbThread *call) {
    x2_soundCtrl.voice_level = (unsigned char)x2_vmArgGet(call, 1);
    return 1;
}

int x2_sePos(SbThread *call) {
    float position[3];
    int voice;
    unsigned int volumePan;

    voice = x2_vmArgGet(call, 1);
    position[0] = x2_I2F(x2_vmArgGet(call, 2)) / 100.0f;
    position[1] = x2_I2F(x2_vmArgGet(call, 3)) / 100.0f;
    position[2] = x2_I2F(x2_vmArgGet(call, 4)) / 100.0f;
    volumePan = x2_seVoicePanVolumeFromPosition(position);
    if (volumePan != 0) {
        x2_seVoiceStart(voice, volumePan >> 8, volumePan & 0xFF);
    }
    return 1;
}

/* Native "bgmse": argument 1 is the voice; argument 2 the volume, -1 when absent; argument 3
   the pan, 0x40 when absent.  The three values go to seVoiceRecordSet. */
int x2_bgmSe(SbThread *call) {
    int voice;
    int volume;
    int pan;

    voice = x2_vmArgGet(call, 1);
    if (x2_vmArgTagIsZero(call, 2) == 0) {
        volume = x2_vmArgGet(call, 2);
    } else {
        volume = -1;
    }
    if (x2_vmArgTagIsZero(call, 3) == 0) {
        pan = x2_vmArgGet(call, 3);
    } else {
        pan = 0x40;
    }
    x2_seVoiceRecordSet(voice, volume, pan);
    return 1;
}

int x2_bgmSePos(SbThread *call) {
    float position[3];
    int voice;

    voice = x2_vmArgGet(call, 1);
    position[0] = x2_I2F(x2_vmArgGet(call, 2)) / 100.0f;
    position[1] = x2_I2F(x2_vmArgGet(call, 3)) / 100.0f;
    position[2] = x2_I2F(x2_vmArgGet(call, 4)) / 100.0f;
    x2_seVoiceRecordAddAt(voice, position);
    return 1;
}

/* Native "bgmFade": argument 1 is the music volume (below 0: the default); argument 2 the
   fade length seVolumeSet hands to seVolumeRampSet, 0 (at once) when absent. */
int x2_bgmFade(SbThread *call) {
    int volume;
    int fade;

    volume = x2_vmArgGet(call, 1);
    if (x2_vmArgTagIsZero(call, 2) == 0) {
        fade = x2_vmArgGet(call, 2);
    } else {
        fade = 0;
    }
    x2_seVolumeSet(volume, fade);
    return 1;
}

int x2_nextBgm(SbThread *call) {
    x2_bgmNameListIndex = (unsigned char)x2_vmArgGet(call, 1);
    return 1;
}

/* Native "bgm": argument 1 names the track; the name is resolved through vmKeyedEntryGet and
   passed to seBgmNameSet, which starts it (an empty name stops the music). */
int x2_runtimeBgm(SbThread *call) {
    int trackRef;
    char *trackName;

    trackRef = x2_vmArgGet(call, 1);
    trackName = x2_vmKeyedEntryGet(call, trackRef);
    x2_seBgmNameSet(trackName);
    return 1;
}

extern SbNativeMethod x2_runtimeNativeTable[];
extern char x2_runtimeModuleName[];

/* Native "Vibration", at least 4 arguments.  When vmArgTagIsZero reports argument 1 as
   absent (nonzero), the fade is stopped (Vibration_Stop); otherwise argument 1 goes to
   Vibration_Set_Weak and arguments 2 to 4 start a Vibration_Set_Strong. */
int x2_runtimeVibration(SbThread *call) {
    int value;
    int targetValue;
    int currentValue;
    int framesTotal;

    if (x2_VM_PLUGIN_CNT_GET(call) < 4) {
        x2_sbSlotJumpRequest(call, 2);
        return 0;
    }
    if (x2_vmArgTagIsZero(call, 1) != 0) {
        x2_Vibration_Stop();
        return 1;
    }
    value = x2_vmArgGet(call, 1);
    targetValue = x2_vmArgGet(call, 2);
    currentValue = x2_vmArgGet(call, 3);
    framesTotal = x2_vmArgGet(call, 4);
    x2_Vibration_Set_Weak(value);
    x2_Vibration_Set_Strong(targetValue, currentValue, framesTotal);
    return 1;
}

/* Registers the "runtime" script module: runtimeModuleName holds its name string and
   runtimeNativeTable its table of name/function pointer pairs (setNumber, setLocater,
   setElevator, ...).  Called from scriptRegisterModules. */
void x2_runtimeRegisterNatives(void) {
    x2_sbNativeOwnerAdd(x2_runtimeModuleName, x2_runtimeNativeTable);
}

char x2_runtimeModuleName[8] = "runtime";
SbNativeMethod x2_runtimeNativeTable[35] = {{x2_runtimeNativeNameSetNumber, x2_runtimeSetNumber},
                                         {x2_runtimeNativeNameSetLocater, x2_runtimeSetLocater},
                                         {x2_runtimeNativeNameSetElevator, x2_runtimeSetElevator},
                                         {x2_runtimeNativeNameSetLastDan, x2_runtimeSetLastDan},
                                         {x2_runtimeNativeNameSetPlayer, x2_runtimeSetPlayer},
                                         {x2_runtimeNativeNameItem, x2_runtimeItem},
                                         {x2_runtimeNativeNameTimeAttack, x2_runtimeTimeAttack},
                                         {x2_runtimeNativeNameGetAnalogR, x2_runtimeGetAnalogR},
                                         {x2_runtimeNativeNameProgEffect, x2_runtimeProgEffect},
                                         {x2_runtimeNativeNameChangeRobo, x2_changeRobo},
                                         {x2_runtimeNativeNameMessage, x2_runtimeMessage},
                                         {x2_runtimeNativeNameJumpCF, x2_runtimeJumpCf},
                                         {x2_runtimeNativeNameMapChange, x2_runtimeMapChange},
                                         {x2_runtimeNativeNameFade, x2_runtimeFade},
                                         {x2_runtimeNativeNameSetFlag, x2_runtimeSetFlag},
                                         {x2_runtimeNativeNameGetFlag, x2_runtimeGetFlag},
                                         {x2_runtimeNativeNameSetFog, x2_runtimeSetMapFog},
                                         {x2_runtimeNativeNameSetItai, x2_runtimeSetItai},
                                         {x2_runtimeNativeNameSetLight, x2_runtimeSetMapLight},
                                         {x2_runtimeNativeNameSystem, x2_runtimeSystem},
                                         {x2_runtimeNativeNameMpeg2, x2_mpeg2},
                                         {x2_runtimeNativeNameAdx, x2_adx},
                                         {x2_runtimeNativeNameAdxload, x2_adxLoad},
                                         {x2_runtimeNativeNameAdxplay, x2_adxPlay},
                                         {x2_runtimeNativeNameSe, x2_runtimeSe},
                                         {x2_runtimeNativeNameSePos, x2_sePos},
                                         {x2_runtimeNativeNameSeVol, x2_seVol},
                                         {x2_runtimeNativeNameBgmse, x2_bgmSe},
                                         {x2_runtimeNativeNameBgmsePos, x2_bgmSePos},
                                         {x2_runtimeNativeNameBgmFade, x2_bgmFade},
                                         {x2_runtimeNativeNameNextBgm, x2_nextBgm},
                                         {x2_runtimeNativeNameBgm, x2_runtimeBgm},
                                         {x2_runtimeNativeNameVibration, x2_runtimeVibration},
                                         {x2_runtimeNativeNameSetMapColor, x2_setMapColor},
                                         {0, 0}};

/* TEXT: cells of the tables of this file that x2_text_mount fills. */
static const X2TextCell x2_text_cells[] = {
    X2_TEXT_ARRAY_CELL(x2_itemObtainedCountText, X2_TEXT_MAIN_ITEM_OBTAINED_COUNT_TEXT),
};
X2_TEXT_CELLS(x2_text_cells)
