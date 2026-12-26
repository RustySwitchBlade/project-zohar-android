#include "common.h"
#include "main/enemy_1.h"
#include "shared.h"
#include "main/cfePlugIn.h"
#include "main/elevator.h"
#include "main/gifState.h"
#include "main/runtime.h"
#include "main/runtime_enepc.h"
#include "main/runtime_uwamono_door.h"
#include "main/get_ladder.h"
#include "main/runtime_camera.h"
#include "main/runtime_math.h"
#include "main/runtime_menu.h"
#include "main/talk_natives.h"
#include "main/xenoActor.h"
#include "main/sef.h"
#include "main/undulate.h"
#include "main/game_data.h"
#include "main/ytachi_test.h"
#include "main/uwamono_objx.h"
#include "main/uwamono_record.h"
#include "ov01/sb_vm.h"
#include "ov01/sb_natives.h"
#include "ov01/data_record_get.h"
#include "ov01/sb_natives_unit.h"
#include "main/pxy_packet_state.h"
#include "main/nml_model_set.h"
#include "main/get.h"
#include "main/init_uwamono_sys.h"
#include "main/res_get_path.h"
#include "main/srs_file.h"

/* Index of the first used record (kind != MAP_KIND_FREE) whose id is key; -1 when there is none. */
int x2_uwamonoFindIndexByShortKey(short key) {
    UwamonoRecord *record = x2_uwamonoRecords;
    int index;

    for (index = 0; index < MAP_RECORD_COUNT; index++, record++) {
        if (record->kind != MAP_KIND_FREE && record->id == key) {
            return index;
        }
    }
    return -1;
}

/* A second copy of uwamonoFindIndexByShortKey. */
int x2_uwamonoFindIndexByKey(short key) {
    UwamonoRecord *record = x2_uwamonoRecords;
    int index;

    for (index = 0; index < MAP_RECORD_COUNT; index++, record++) {
        if (record->kind != MAP_KIND_FREE && record->id == key) {
            return index;
        }
    }
    return -1;
}

void x2_uwamonoObjectEntryPositionGet(Vector4 *destination, int index) {
    UwamonoPose *entry = (UwamonoPose *)((unsigned char *)x2_mapObjectTable + x2_mapObjectTable->entryMatrixOffset) + index;

    destination->x = entry->matrix[3][0];
    destination->y = entry->matrix[3][1];
    destination->z = entry->matrix[3][2];
    destination->w = 1.0f;
}


/* Euler angles of the rotation rows of table entry index: x from the pitch row, y from the
 * heading of the third row, z from the roll (reflected across pi when the up row points down). */
void x2_uwamonoObjectEntryAnglesGet(Vector4 *angles, int index) {
    UwamonoPose *entry = (UwamonoPose *)((unsigned char *)x2_mapObjectTable + x2_mapObjectTable->entryMatrixOffset) + index;
    float roll;

    if (entry->matrix[1][1] >= 0.0f) {
        double sine = entry->matrix[0][1];
        float cosineSquared = 1.0f - entry->matrix[2][1] * entry->matrix[2][1];

        roll = zgs_console_asin(ZGS_DOUBLE_TO_FLOAT(sine / sqrt(cosineSquared)));
    } else {
        double sine = entry->matrix[0][1];
        float cosineSquared = 1.0f - entry->matrix[2][1] * entry->matrix[2][1];

        roll = 3.1415927f - zgs_console_asin(ZGS_DOUBLE_TO_FLOAT(sine / sqrt(cosineSquared)));
    }
    angles->x = zgs_console_asin(entry->matrix[2][1]);
    angles->y = atan2f(entry->matrix[2][0], entry->matrix[2][2]);
    angles->z = roll;
    angles->w = 1.0f;
}

/* Registers each script native module in turn: objx, enepc, runtime, ladder, camera, math, menu, uwamono, cfe and
 * elevator (elvReset), then the scriptRegisterNatives tables (talk, g2path, seg) and the runtime state (samp, deb). */
void x2_scriptRegisterModules(void) {
    x2_objxRegisterNatives();
    x2_enepcRegisterNatives();
    x2_runtimeRegisterNatives();
    x2_ladderRegisterNatives();
    x2_cameraRegisterNatives();
    x2_mathRegisterNatives();
    x2_menuRegisterNatives();
    x2_uwamonoRegisterNatives();
    x2_cfeRegisterPlugIn();
    x2_elvReset();
    x2_scriptRegisterNatives();
    x2_runtimeInitState();
}

/* PORT: a script may name a record that does not exist (any more). The original changed the memory before
 * uwamonoRecords then, which did no harm on the console. Here the natives of this file leave such a call without
 * effect, as the original's own "move" and "setParent" do. */

/* Native "getParam": [key], param. With a key: the position (0..2, hundredths) or the rotation
 * (3..5, hundredths of a degree) of that record, for MAP_KIND_ACTOR, MODEL and ACTOR_STATIC.
 * Without a key: 6 the current actor's kind, 7 the state argument (-2 when the game was loaded
 * from a save), 8 bit 11 of the control word, 9 the area group of the current record's key.
 * -1 when there is no such value. */
int x2_objxGetParam(SbThread *thread) {
    UwamonoRecord *current = &x2_uwamonoRecords[x2_uwamonoCurrentIndex];
    int result;
    int index;
    int key;
    int param;

    result = -1;
    if (x2_VM_PLUGIN_CNT_GET(thread) != 2) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    if (x2_vmArgTagIsZero(thread, 1) == 0) {
        key = x2_vmArgGet(thread, 1);
        index = x2_uwamonoFindIndexByShortKey((short)key);
    } else {
        index = -1;
    }
    param = x2_vmArgGet(thread, 2);
    if (index == -1) {
        switch (param) {
        case 6: result = x2_uwamonoRecords[x2_uwamonoCurrentIndex].body.actor->kind; break;
        case 7: result = x2_gameWork.loadStage != 0 ? -2 : x2_gameWork.entryKey; break;
        case 8: result = (x2_gameWork.control & 0x800) >> 11; break;
        case 9:
            key = current->key;
            if (key >= 0x10001 && key <= 0x10007) {
                result = 0;
            }
            if (key >= 0x10009 && key <= 0x1000D) {
                result = 1;
            }
            if (key >= 0x1000F && key <= 0x10014) {
                result = 2;
            }
            if (key >= 0x10015 && key <= 0x1001A) {
                result = 3;
            }
            if (key >= 0x1001B && key <= 0x10021) {
                result = 4;
            }
            if (key >= 0x10022 && key <= 0x10024) {
                result = 5;
            }
            if (key >= 0x10025 && key <= 0x1002B) {
                result = 6;
            }
            if (key == 0x14002) {
                result = 7;
            }
            if (key == 0x14003) {
                result = 8;
            }
            if (key == 0x14005) {
                result = 9;
            }
            break;
        }
    } else {
        switch (x2_uwamonoRecords[index].kind) {
        case MAP_KIND_ACTOR:
        case MAP_KIND_MODEL:
        case MAP_KIND_ACTOR_STATIC:
            switch (param) {
            case 0: result = (int)(x2_uwamonoRecords[index].positionCoords[0] * 100.0f); break;
            case 1: result = (int)(x2_uwamonoRecords[index].positionCoords[1] * 100.0f); break;
            case 2: result = (int)(x2_uwamonoRecords[index].positionCoords[2] * 100.0f); break;
            case 3: result = (int)(x2_uwamonoRecords[index].rotationCoords[0] / 3.1415927f * 180.0f * 100.0f); break;
            case 4: result = (int)(x2_uwamonoRecords[index].rotationCoords[1] / 3.1415927f * 180.0f * 100.0f); break;
            case 5: result = (int)(x2_uwamonoRecords[index].rotationCoords[2] / 3.1415927f * 180.0f * 100.0f); break;
            }
            break;
        }
    }
    return result;
}

/* Native "move": key, frames, x, y, z (hundredths of a unit; an omitted component keeps the record's position),
 * [motion], [mode]: starts the record moving to the point. */
int x2_objxMove(SbThread *thread) {
    int key;
    int index;
    int frames;
    int motion;
    signed char mode;
    Vector4Elements destination;

    if (x2_VM_PLUGIN_CNT_GET(thread) < 5) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    frames = x2_vmArgTagIsZero(thread, 2) != 0 ? 0 : x2_vmArgGet(thread, 2);
    destination.vector.x =
        x2_vmArgTagIsZero(thread, 3) != 0 ? x2_uwamonoRecords[index].positionCoords[0] : (float)x2_vmArgGet(thread, 3) / 100.0f;
    destination.vector.y =
        x2_vmArgTagIsZero(thread, 4) != 0 ? x2_uwamonoRecords[index].positionCoords[1] : (float)x2_vmArgGet(thread, 4) / 100.0f;
    destination.vector.z =
        x2_vmArgTagIsZero(thread, 5) != 0 ? x2_uwamonoRecords[index].positionCoords[2] : (float)x2_vmArgGet(thread, 5) / 100.0f;
    motion = x2_vmArgTagIsZero(thread, 6) != 0 ? -1 : x2_vmArgGet(thread, 6);
    mode = x2_vmArgTagIsZero(thread, 7) != 0 ? 0 : (signed char)x2_vmArgGet(thread, 7);
    x2_uwamonoStartMove(index, &destination, frames, motion != -1, motion, mode);
    return 1;
}

/* Moves record index to destination over frames (at once when frames is 0, also on the actor of
 * an actor record). With a motion an actor record also turns towards the destination over 15
 * frames, the shorter way round. Flag, part and free records are not moved. */
void x2_uwamonoStartMove(int index, Vector4Elements *destination, int frames, signed char hasMotion, int motion,
                      signed char mode) {
    UwamonoRecord *record = &x2_uwamonoRecords[index];
    float angle;

    switch (record->kind) {
    case MAP_KIND_ACTOR:
    case MAP_KIND_MODEL:
    case MAP_KIND_ACTOR_STATIC:
    case MAP_KIND_EFFECT:
    case MAP_KIND_MOVER:
        if (frames == 0) {
            if (hasMotion == 1) {
                record->position.y = x2_unduGetSlotHeight(index, &destination->vector, record->body.motions->id,
                                                       record->body.motions->groundId, 0);
            }
            if (record->kind == MAP_KIND_ACTOR_STATIC || record->kind == MAP_KIND_ACTOR) {
                struct XenoActor *actor = record->body.actor;

                actor->position.x = record->position.x = destination->vector.x;
                actor->position.y = record->position.y = destination->vector.y;
                actor->position.z = record->position.z = destination->vector.z;
                x2_XenoActorPushMatrix(actor);
            } else {
                record->position.x = destination->vector.x;
                record->position.y = destination->vector.y;
                record->position.z = destination->vector.z;
            }
            record->moveCount = 0;
            record->moveStep = -1;
        } else {
            record->moveFrom.x = record->position.x;
            record->moveFrom.y = record->position.y;
            record->moveFrom.z = record->position.z;
            record->moveTo.x = destination->vector.x;
            record->moveTo.y = destination->vector.y;
            record->moveTo.z = destination->vector.z;
            record->moveCount = frames;
            record->moveStep = 0;
            if (hasMotion == 1) {
                record->flags |= 0x8000000;
            } else {
                record->flags &= ~0x8000000;
            }
            if (record->kind == MAP_KIND_ACTOR_STATIC || record->kind == MAP_KIND_ACTOR) {
                if (motion != -1) {
                    x2_XenoActorCheckMode(record->body.actor, motion);
                    record->turnToCoords[0] = record->turnFromCoords[0] = record->rotationCoords[0];
                    record->turnFromCoords[1] = record->rotationCoords[1];
                    record->turnFromCoords[2] = record->rotationCoords[2];
                    angle = x2_Get_Angle(&record->moveFrom, &record->moveTo);
                    record->turnToCoords[1] = angle;
                    if (angle < record->turnFromCoords[1]) {
                        if (record->turnFromCoords[1] - angle >= 3.1415927f) {
                            record->turnToCoords[1] = angle + 6.2831855f;
                        }
                    }
                    if (record->turnFromCoords[1] < record->turnToCoords[1]) {
                        if (record->turnToCoords[1] - record->turnFromCoords[1] >= 3.1415927f) {
                            record->turnToCoords[1] = record->turnToCoords[1] - 6.2831855f;
                        }
                    }
                    record->turnCount = 15;
                    record->turnToCoords[2] = record->turnFromCoords[2];
                    record->turnStep = 0;
                }
                record->moveEndMode = mode == 1 ? 0 : -1;
            }
        }
        break;
    }
}

/* Native "rotate": key, frames, x, y, z (hundredths of a degree; an omitted component keeps the record's rotation):
 * turns the record to the angles over frames (at once when frames is 0, also on the actor of an
 * actor record). Flag, part, mover and free records are not turned. */
int x2_objxRotate(SbThread *thread) {
    int key;
    int index;
    int frames;
    float angle[3];
    float current[3];

    if (x2_VM_PLUGIN_CNT_GET(thread) != 5) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    frames = x2_vmArgTagIsZero(thread, 2) != 0 ? 0 : x2_vmArgGet(thread, 2);
    angle[0] = x2_vmArgTagIsZero(thread, 3) != 0 ? x2_uwamonoRecords[index].rotationCoords[0]
                                              : (float)x2_vmArgGet(thread, 3) / 100.0f / 180.0f * 3.1415927f;
    angle[1] = x2_vmArgTagIsZero(thread, 4) != 0 ? x2_uwamonoRecords[index].rotationCoords[1]
                                              : (float)x2_vmArgGet(thread, 4) / 100.0f / 180.0f * 3.1415927f;
    angle[2] = x2_vmArgTagIsZero(thread, 5) != 0 ? x2_uwamonoRecords[index].rotationCoords[2]
                                              : (float)x2_vmArgGet(thread, 5) / 100.0f / 180.0f * 3.1415927f;
    current[0] = x2_uwamonoRecords[index].rotationCoords[0];
    current[1] = x2_uwamonoRecords[index].rotationCoords[1];
    current[2] = x2_uwamonoRecords[index].rotationCoords[2];
    switch (x2_uwamonoRecords[index].kind) {
    case MAP_KIND_ACTOR:
    case MAP_KIND_MODEL:
    case MAP_KIND_ACTOR_STATIC:
    case MAP_KIND_EFFECT:
        if (frames == 0) {
            if (x2_uwamonoRecords[index].kind == MAP_KIND_ACTOR_STATIC || x2_uwamonoRecords[index].kind == MAP_KIND_ACTOR) {
                struct XenoActor *actor = x2_uwamonoRecords[index].body.actor;

                actor->rotation.x = actor->direction.x = x2_uwamonoRecords[index].rotationCoords[0] = angle[0];
                actor->rotation.y = actor->direction.y = x2_uwamonoRecords[index].rotationCoords[1] = angle[1];
                actor->rotation.z = actor->direction.z = x2_uwamonoRecords[index].rotationCoords[2] = angle[2];
            } else {
                x2_uwamonoRecords[index].rotationCoords[0] = angle[0];
                x2_uwamonoRecords[index].rotationCoords[1] = angle[1];
                x2_uwamonoRecords[index].rotationCoords[2] = angle[2];
            }
            x2_uwamonoRecords[index].turnStep = -1;
            x2_uwamonoRecords[index].turnCount = 0;
        } else {
            x2_uwamonoRecords[index].turnFromCoords[0] = current[0];
            x2_uwamonoRecords[index].turnFromCoords[1] = current[1];
            x2_uwamonoRecords[index].turnFromCoords[2] = current[2];
            x2_uwamonoRecords[index].turnToCoords[0] = angle[0];
            x2_uwamonoRecords[index].turnToCoords[1] = angle[1];
            x2_uwamonoRecords[index].turnToCoords[2] = angle[2];
            x2_uwamonoRecords[index].turnCount = frames;
            x2_uwamonoRecords[index].turnStep = 0;
        }
        break;
    }
    return 1;
}

/* Native "scale": key, frames, x, y, z (hundredths; 100 is 1.0, an omitted component keeps the record's scale). */
int x2_objxScale(SbThread *thread) {
    int key;
    int index;
    int frames;
    Vector4Elements scale;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 5) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    frames = x2_vmArgTagIsZero(thread, 2) != 0 ? 0 : x2_vmArgGet(thread, 2);
    scale.vector.x =
        x2_vmArgTagIsZero(thread, 3) != 0 ? x2_uwamonoRecords[index].scale.x : (float)x2_vmArgGet(thread, 3) / 100.0f;
    scale.vector.y =
        x2_vmArgTagIsZero(thread, 4) != 0 ? x2_uwamonoRecords[index].scale.y : (float)x2_vmArgGet(thread, 4) / 100.0f;
    scale.vector.z =
        x2_vmArgTagIsZero(thread, 5) != 0 ? x2_uwamonoRecords[index].scale.z : (float)x2_vmArgGet(thread, 5) / 100.0f;
    x2_uwamonoStartScale(index, &scale, frames);
    return 1;
}

/* Scales record index to scale over frames (at once when frames is 0, also on the actor of an actor
 * record). Flag, part, mover and free records are not scaled. */
void x2_uwamonoStartScale(int index, Vector4Elements *scale, int frames) {
    UwamonoRecord *record = &x2_uwamonoRecords[index];
    float current[3];

    current[0] = record->scale.x;
    current[1] = record->scale.y;
    current[2] = record->scale.z;
    switch (record->kind) {
    case MAP_KIND_ACTOR:
    case MAP_KIND_MODEL:
    case MAP_KIND_ACTOR_STATIC:
    case MAP_KIND_EFFECT:
    case MAP_KIND_MODEL_REQUEST:
        if (frames == 0) {
            if (x2_uwamonoRecords[index].kind == MAP_KIND_ACTOR_STATIC || x2_uwamonoRecords[index].kind == MAP_KIND_ACTOR) {
                struct XenoActor *actor = record->body.actor;

                actor->scale.x = record->scale.x = scale->vector.x;
                actor->scale.y = record->scale.y = scale->vector.y;
                actor->scale.z = record->scale.z = scale->vector.z;
                actor->scale.w = record->scale.w = 1.0f;
            } else {
                record->scale.x = scale->vector.x;
                record->scale.y = scale->vector.y;
                record->scale.z = scale->vector.z;
                record->scale.w = 1.0f;
            }
            record->scaleCount = 0;
            record->scaleStep = -1;
        } else {
            record->scaleFrom.x = current[0];
            record->scaleFrom.y = current[1];
            record->scaleFrom.z = current[2];
            record->scaleFrom.w = 1.0f;
            record->scaleTo.x = scale->vector.x;
            record->scaleTo.y = scale->vector.y;
            record->scaleTo.z = scale->vector.z;
            record->scaleCount = frames;
            record->scaleTo.w = 1.0f;
            record->scaleStep = 0;
        }
        break;
    }
}

/* Native "transparent": key, frames, transparency (percent; an omitted transparency keeps the record's,
 * omitted frames means at once). */
int x2_objxTransparent(SbThread *thread) {
    int key;
    int index;
    int frames;
    float value;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 3) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    if (x2_vmArgTagIsZero(thread, 2) == 0) {
        frames = x2_vmArgGet(thread, 2);
    } else {
        frames = 0;
    }
    if (x2_vmArgTagIsZero(thread, 3) != 0) {
        value = x2_uwamonoRecords[index].transparency;
    } else {
        value = (float)x2_vmArgGet(thread, 3);
    }
    x2_uwamonoStartTransparency(index, frames, value);
    return 1;
}

/* Changes the transparency of record index to value over frames, at once when frames is 0. */
void x2_uwamonoStartTransparency(int index, int frames, float value) {
    UwamonoRecord *record = &x2_uwamonoRecords[index];

    if (frames == 0) {
        record->transparency = value;
        record->transparencyStep = -1;
        record->transparencyCount = -1;
    } else {
        record->transparencyCount = frames;
        record->transparencyTo = value;
        record->transparencyStep = 0;
        record->transparencyFrom = record->transparency;
    }
}

/* Native "offsetPivot": key, x, y, z (hundredths of a unit): the pivot of the record; an omitted component is kept. */
int x2_objxOffsetPivot(SbThread *thread) {
    int key;
    int index;
    UwamonoRecord *record;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 4) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    record = &x2_uwamonoRecords[index];
    record->pivot.x = x2_vmArgTagIsZero(thread, 2) != 0 ? record->pivot.x : (float)x2_vmArgGet(thread, 2) / 100.0f;
    record->pivot.y = x2_vmArgTagIsZero(thread, 3) != 0 ? record->pivot.y : (float)x2_vmArgGet(thread, 3) / 100.0f;
    record->pivot.z = x2_vmArgTagIsZero(thread, 4) != 0 ? record->pivot.z : (float)x2_vmArgGet(thread, 4) / 100.0f;
    record->pivot.w = 1.0f;
    return 1;
}

/* Native "enableFlags": key, bits, [target]: sets flag bits on the record; target 99 sets them on every used
 * record, another target on every record of that kind. */
int x2_objxEnableFlags(SbThread *thread) {
    int key;
    int index;
    int bits;
    int target;
    int i;

    if (x2_VM_PLUGIN_CNT_GET(thread) < 2) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    bits = x2_vmArgGet(thread, 2);
    if (x2_vmArgTagIsZero(thread, 3) != 0) {
        target = -1;
    } else {
        target = x2_vmArgGet(thread, 3);
    }
    if (target == -1) {
        if (index != -1) {
            x2_uwamonoRecords[index].flags |= bits;
        }
    } else if (target == 99) {
        for (i = 0; i < MAP_RECORD_COUNT; i++) {
            if (x2_uwamonoRecords[i].kind != MAP_KIND_FREE) {
                x2_uwamonoRecords[i].flags |= bits;
            }
        }
    } else {
        for (i = 0; i < MAP_RECORD_COUNT; i++) {
            if (x2_uwamonoRecords[i].kind == target) {
                x2_uwamonoRecords[i].flags |= bits;
            }
        }
    }
    return 1;
}

/* Native "disableFlags": key, bits, [target]: clears flag bits on the record (every record of kind target when
 * target is given); clearing bit 0x20000 also releases the record's rider effects. */
int x2_objxDisableFlags(SbThread *thread) {
    int key;
    int index;
    int bits;
    int target;
    int first;
    int last;
    int i;
    UwamonoRecord *record;

    if (x2_VM_PLUGIN_CNT_GET(thread) < 2) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    bits = x2_vmArgGet(thread, 2);
    target = x2_vmArgTagIsZero(thread, 3) != 0 ? -1 : x2_vmArgGet(thread, 3);
    if (target == -1) {
        /* The colour block puzzle of the Omega System (place 5110) names its destroyed blocks here. */
        if (index == -1) {
            return 1;
        }
        first = index;
        last = index + 1;
    } else {
        first = 0;
        last = MAP_RECORD_COUNT;
    }
    for (i = first; i < last; i++) {
        if (x2_uwamonoRecords[i].kind == target || target == -1) {
            x2_uwamonoRecords[i].flags &= ~bits;
            if (bits & 0x20000) {
                record = &x2_uwamonoRecords[i];
                record->state = 0;
                if (record->handles[1] != 0) {
                    x2_sefDeleteEffectCf(record->handles[1]);
                }
                if (record->handles[2] != 0) {
                    x2_sefDeleteEffectCf(record->handles[2]);
                }
                record->handles[1] = record->handles[2] = 0;
            }
        }
    }
    return 1;
}

/* Native "setRotateTurn": key, order: the rotation order of the record. */
int x2_objxSetRotateTurn(SbThread *thread) {
    int key;
    int index;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 2) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    x2_uwamonoRecords[index].rotationOrder = x2_vmArgGet(thread, 2);
    return 1;
}

/* Native "setParent": key, [other], [attach]: with attach, the record's effect is owned by other's actor
 * (or by other's record when it has no actor); otherwise other becomes the record's target. */
int x2_objxSetParent(SbThread *thread) {
    int key;
    int index;
    int other;

    if (x2_VM_PLUGIN_CNT_GET(thread) < 2) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    other = x2_vmArgTagIsZero(thread, 2) != 0 ? -1 : x2_uwamonoFindIndexByShortKey((short)x2_vmArgGet(thread, 2));
    if (x2_vmArgTagIsZero(thread, 3) == 0) {
        if (other == -1) {
            return 1;
        }
        if (x2_uwamonoRecords[other].body.actor != 0) {
            x2_sefSetRecordOwner(x2_uwamonoRecords[index].handles[0], x2_uwamonoRecords[other].body.actor);
            x2_XenoActorPushMatrix(x2_uwamonoRecords[other].body.actor);
            x2_uwamonoRecords[other].releaseNextIndex = index;
        } else {
            x2_sefSetRecordOwnerMarked(x2_uwamonoRecords[index].handles[0], &x2_uwamonoRecords[other]);
            x2_uwamonoRecords[other].releaseNextIndex = index;
        }
    } else {
        x2_uwamonoSetTarget(index, other, 1);
    }
    return 1;
}

/* Makes target the parent of record index. When either record is an actor record the record walks
 * to the target: the 128 points of the path are prepared, the state block starts action 5.
 * Otherwise the record keeps its offset from the target; with no target (-1) and flag 1 it takes its
 * position and rotation from its placement matrix instead. Returns 1. */
int x2_uwamonoSetTarget(int index, int target, short flag) {
    int i;
    float roll;

    /* Without a target there is nothing to walk to, for an actor record too. */
    if (target >= 0 &&
        (x2_uwamonoRecords[index].kind == MAP_KIND_ACTOR_STATIC || x2_uwamonoRecords[index].kind == MAP_KIND_ACTOR ||
         x2_uwamonoRecords[target].kind == MAP_KIND_ACTOR_STATIC || x2_uwamonoRecords[target].kind == MAP_KIND_ACTOR)) {
        x2_uwamonoRecords[index].parent = target;
        for (i = 0; i < 128; i++) {
            x2_Get_MiddlePoint(&x2_uwamonoRecords[index].position, &x2_uwamonoRecords[target].position, (short)i, 128,
                            &x2_uwamonoRecords[index].body.motions->path[i]);
        }
        x2_uwamonoRecords[index].body.motions->mode = 1;
        x2_uwamonoRecords[index].body.motions->pathStep = 0;
        x2_Enemy_ActionReady(index, 5);
        return 1;
    }
    if (target == -1) {
        if (flag == 1) {
            x2_uwamonoRecords[index].positionCoords[0] = x2_uwamonoRecords[index].matrix[3][0];
            x2_uwamonoRecords[index].positionCoords[1] = x2_uwamonoRecords[index].matrix[3][1];
            x2_uwamonoRecords[index].positionCoords[2] = x2_uwamonoRecords[index].matrix[3][2];
            x2_uwamonoRecords[index].positionCoords[3] = 1.0f;
            if (x2_uwamonoRecords[index].matrix[1][1] >= 0.0f) {
                double sine = x2_uwamonoRecords[index].matrix[0][1];
                float cosineSquared =
                    1.0f - x2_uwamonoRecords[index].matrix[2][1] * x2_uwamonoRecords[index].matrix[2][1];

                roll = zgs_console_asin(ZGS_DOUBLE_TO_FLOAT(sine / sqrt(cosineSquared)));
            } else {
                double sine = x2_uwamonoRecords[index].matrix[0][1];
                float cosineSquared =
                    1.0f - x2_uwamonoRecords[index].matrix[2][1] * x2_uwamonoRecords[index].matrix[2][1];

                roll = 3.1415927f - zgs_console_asin(ZGS_DOUBLE_TO_FLOAT(sine / sqrt(cosineSquared)));
            }
            x2_uwamonoRecords[index].rotationCoords[0] = zgs_console_asin(x2_uwamonoRecords[index].matrix[2][1]);
            x2_uwamonoRecords[index].rotationCoords[1] =
                atan2f(x2_uwamonoRecords[index].matrix[2][0], x2_uwamonoRecords[index].matrix[2][2]);
            x2_uwamonoRecords[index].rotationCoords[2] = roll;
            x2_uwamonoRecords[index].rotationCoords[3] = 1.0f;
        }
    } else {
        x2_uwamonoRecords[index].savedPositionCoords[0] =
            x2_uwamonoRecords[index].positionCoords[0] - x2_uwamonoRecords[target].positionCoords[0];
        x2_uwamonoRecords[index].savedPositionCoords[1] =
            x2_uwamonoRecords[index].positionCoords[1] - x2_uwamonoRecords[target].positionCoords[1];
        x2_uwamonoRecords[index].savedPositionCoords[2] =
            x2_uwamonoRecords[index].positionCoords[2] - x2_uwamonoRecords[target].positionCoords[2];
        x2_uwamonoRecords[index].savedRotationCoords[0] =
            x2_uwamonoRecords[index].rotationCoords[0] - x2_uwamonoRecords[target].rotationCoords[0];
        x2_uwamonoRecords[index].savedRotationCoords[1] =
            x2_uwamonoRecords[index].rotationCoords[1] - x2_uwamonoRecords[target].rotationCoords[1];
        x2_uwamonoRecords[index].savedRotationCoords[2] =
            x2_uwamonoRecords[index].rotationCoords[2] - x2_uwamonoRecords[target].rotationCoords[2];
    }
    x2_uwamonoRecords[index].parent = target;
    x2_uwamonoRecords[index].attached = flag;
    return 1;
}

/* Native "setPair": key, otherKey: links the two records to look at each other; when the other record is
 * an effect (MAP_KIND_EFFECT) the effect is owned by this record's actor instead. */
int x2_objxSetPair(SbThread *thread) {
    int key;
    int index[2];
    UwamonoRecord *record;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 2) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index[0] = x2_uwamonoFindIndexByShortKey((short)key);
    key = x2_vmArgGet(thread, 2);
    index[1] = x2_uwamonoFindIndexByShortKey((short)key);
    if (index[0] == -1) {
        return 1;
    }
    if (index[1] != -1 && x2_uwamonoRecords[index[1]].kind == MAP_KIND_EFFECT) {
        x2_sefSetRecordOwner(x2_uwamonoRecords[index[1]].handles[0], x2_uwamonoRecords[index[0]].body.actor);
    } else {
        record = &x2_uwamonoRecords[index[0]];
        record->partnerLink = index[1];
        if (index[1] != -1) {
            x2_uwamonoRecords[index[1]].partnerLink = index[0];
        }
    }
    return 1;
}

/* Native: key, step (tenths), speed (percent); step -1 clears the move steps instead. */
int x2_setStepMove(SbThread *thread) {
    int key;
    int index;
    float step;
    float speed;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 3) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    step = (float)x2_vmArgGet(thread, 2) / 10.0f;
    speed = (float)x2_vmArgGet(thread, 3) / 100.0f;
    if (x2_vmArgGet(thread, 2) == -1) {
        x2_uwamonoClearMoveResetWord(index);
    } else {
        x2_uwamonoAddMoveStep(index, step, speed);
    }
    return 1;
}

/* Native: key, step (tenths), speed (percent); step -1 clears the rotate steps instead. */
int x2_setStepRotate(SbThread *thread) {
    int key;
    int index;
    float step;
    float speed;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 3) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    step = (float)x2_vmArgGet(thread, 2) / 10.0f;
    speed = (float)x2_vmArgGet(thread, 3) / 100.0f;
    if (x2_vmArgGet(thread, 2) == -1) {
        x2_uwamonoClearRotateResetWord(index);
    } else {
        x2_uwamonoAddRotateStep(index, step, speed);
    }
    return 1;
}

/* The original reaches the actor and motions of the record through the uwamonoSlotTable label (uwamonoRecords + 0x330),
 * a different relocation than uwamonoRecords, so these two natives keep it. */

/* Native "changeId": key, groundId: the map block 0x100 entry of the record's ground. */
int x2_objxChangeId(SbThread *thread) {
    int key;
    int index;
    int groundId;
    MapFixupEntry *ground;
    UwamonoSlot *slot;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 2) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    groundId = x2_vmArgGet(thread, 2);
    ground = x2_UnduDataGetHeader(0x100, groundId);
    slot = &uwamonoSlotTable[index];
    slot->body.actor->collision.block = ground;
    slot->body.motions->groundId = groundId;
    return 1;
}

/* Native "footId": key, id: the map block 0x700 entry of the record's footstep sound. */
int x2_objxFootId(SbThread *thread) {
    int key;
    int index;

    if (x2_VM_PLUGIN_CNT_GET(thread) != 2) {
        x2_sbSlotJumpRequest(thread, 2);
        return 0;
    }
    key = x2_vmArgGet(thread, 1);
    index = x2_uwamonoFindIndexByShortKey((short)key);
    if (index == -1) {
        return 1;
    }
    x2_uwamonoRecords[index].body.motions->footId = x2_vmArgGet(thread, 2);
    return 1;
}

/* Native entries of the objx module: (name, function) pairs of 8 bytes. */
extern SbNativeMethod x2_objxNatives[];
/* Module name "objx". */
extern char x2_objxModuleName[];

/* Registers the objx script natives; called by the module registration in scriptRegisterModules. */
void x2_objxRegisterNatives(void) {
    x2_sbNativeOwnerAdd(x2_objxModuleName, x2_objxNatives);
}

/* .data of this file (0x3E6DC0): the objx script natives. */
SbNativeMethod x2_objxNatives[16] = {
    {"getParam", x2_objxGetParam},
    {"move", x2_objxMove},
    {"rotate", x2_objxRotate},
    {"scale", x2_objxScale},
    {"transparent", x2_objxTransparent},
    {"offsetPivot", x2_objxOffsetPivot},
    {"setRotateTurn", x2_objxSetRotateTurn},
    {"setStepMove", x2_setStepMove},
    {"setStepRotate", x2_setStepRotate},
    {"enableFlags", x2_objxEnableFlags},
    {"disableFlags", x2_objxDisableFlags},
    {"setParent", x2_objxSetParent},
    {"setPair", x2_objxSetPair},
    {"changeId", x2_objxChangeId},
    {"footId", x2_objxFootId},
    {0, 0},
};

char x2_objxModuleName[8] = "objx";
