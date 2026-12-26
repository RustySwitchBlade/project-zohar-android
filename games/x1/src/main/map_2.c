#include "common.h"
#include "map_2.h"
#include "main/xgl_2.h"
#include "main/map_2.h"
#include "main/mdl.h"
#include "main/nml_model_set.h"
#include "main/res_get_path.h"
#include "main/act_1.h"
#include "main/field_step.h"

#include <string.h>
#include "x1_item_key.h"

#ifndef NULL
#define NULL ((void *)0)
#endif

#define MAP_UNIT_RESOURCE_GROUP_MASK 0x7F00 /* fallback: the group's first resource */
#define MAP_UNIT_SERIAL_UNIT6003 0x6025     /* gets unit6003_update as typeUpdate */
#define MAP_UNIT_TEXMAP_SIZE_DEFAULT 16

/* MapUnitRecord.flags */
#define MAP_UNIT_FLAG_SUSPENDED 0x10 /* update is skipped */
#define MAP_UNIT_FLAG_SHADOW_MAP 0x20
#define MAP_UNIT_FLAG_CLIP 0x40

/* parentMatrixIndex: bit 15 marks a joint matrix, the low 15 bits index it. */
#define MAP_PARENT_MATRIX_JOINT 0x8000
#define MAP_PARENT_MATRIX_MASK 0x7FFF

extern void *x1_RES_loadFile(int command, int callback, int resource_id, int flags);
extern void x1_LOG(const char *format, ...);
extern void x1_MDL_create(MdlHandle *model, const void *resource);
extern void x1_unit6003_update(MapUnitRecord *unit);
/* The entry functions of the model library (main/nml_model_set.c). */
extern void x1_nmlModelSetShadowMapEntry(void);
extern void x1_nmlModelEntry(NmlModel *model);

/*
 * Loads the model for `resource_id`, falling back to the group's first resource
 * when that fails, and stores it in the unit: the model file, its texture set
 * and the model draw record of the unit.
 *
 * The original returned what MDL_create left in the result register, which no
 * caller reads. Here the result is 0.
 */
int x1_MAP_loadUnitResource(MapUnitRecord *unit, int resource_id) {
    ResourceFileSet *resource = x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL_NO_JOINTS, resource_id, 0);
    void *model;
    const char *texture;

    if (resource == 0) {
        resource =
            x1_RES_loadFile(RES_LOAD_ANY_BLOCK, RES_TYPE_MODEL_NO_JOINTS, resource_id & MAP_UNIT_RESOURCE_GROUP_MASK, 0);
    }

    if (resource != 0) {
        model = resource->first_file;
        texture = resource->second_file;
    } else {
        model = 0;
        texture = 0;
    }

    if (model == 0) {
        /* Report the missing model resource. */
        /* JP: モデルが見つかりませんでした。\n
         * EN: Model not found.\n */
        x1_LOG("\245\342\245\307\245\353\244\254\270\253\244\304\244\253\244\352\244\336\244\273\244\363\244\307\244\267"
            "\244\277\241\243\n");
    }

    unit->resourceStatus = texture;
    unit->resourceModel = model;
    unit->model = model;
    x1_MDL_create((MdlHandle *)unit->modelBlock, model);
    return 0;
}

/* Resets every record in MapUnit to its default state. */
void x1_MAP_initUnit(void) {
    MapUnitRecord *unit = x1_MapUnit;
    int i;
    int j;

    for (i = 0; i < MAP_UNIT_COUNT; i++) {
        unit->flags = 0;
        unit->serial = -1;
        unit->update = 0;
        unit->draw = 0;
        unit->typeUpdate = 0;
        unit->resourceModel = 0;
        unit->sequence = 0;
        unit->scale.x = 1.0f;
        unit->scale.y = 1.0f;
        unit->scale.z = 1.0f;
        unit->scale.w = 1.0f;
        unit->position.x = 0;
        unit->position.y = 0;
        unit->position.z = 0;
        unit->position.w = 1.0f;
        unit->modelPosition[0] = 0;
        unit->modelPosition[1] = 0;
        unit->modelPosition[2] = 0;
        unit->modelPosition[3] = 1.0f;
        unit->render_command = 0;
        unit->filter_mode = 0;
        unit->texMapMode = 0;
        unit->texMapSize = MAP_UNIT_TEXMAP_SIZE_DEFAULT;
        unit->shadow_map_count = 0;
        unit->texMapWeight = 0.5f;
        unit->sort_offset = 0;
        unit->monitor_priority = 0;
        for (j = 0; j < 2; j++) {
            unit->cleared_d8[j] = 0;
        }
        for (j = 0; j < 2; j++) {
            unit->modelResourceWords[j] = 0;
        }
        for (j = 0; j < 3; j++) {
            unit->effectCf[j] = 0;
        }
        unit->parent = 0;
        unit->modelState = 0;
        unit++;
    }
}

/*
 * Claims the record at `slot` (the first free slot when `slot` is negative) for
 * `serial` and returns it, or returns 0 when no slot is free. Serial
 * MAP_UNIT_SERIAL_UNIT6003 also gets unit6003_update as its type update.
 */
MapUnitRecord *x1_MAP_createUnit(int slot, int serial) {
    MapUnitRecord *unit;
    int i;
    void (*typeUpdate)(MapUnitRecord *);

    if (slot < 0) {
        for (i = 0; i < MAP_UNIT_COUNT; i++) {
            if (x1_MapUnit[i].serial < 0) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            return 0;
        }
    }
    unit = &x1_MapUnit[slot];
    unit->slot = slot;
    unit->serial = serial;
    unit->scale.x = 1.0f;
    unit->scale.y = 1.0f;
    unit->scale.z = 1.0f;
    unit->scale.w = 1.0f;
    unit->modelPosition[0] = 0;
    unit->modelPosition[1] = 0;
    unit->modelPosition[2] = 0;
    unit->modelPosition[3] = 1.0f;
    unit->sequence = 0;
    if (serial == MAP_UNIT_SERIAL_UNIT6003) {
        typeUpdate = x1_unit6003_update;
    } else {
        typeUpdate = 0;
    }
    unit->update = 0;
    unit->draw = 0;
    unit->actionSub = 0;
    unit->typeUpdate = typeUpdate;
    for (i = 2; i >= 0; i--) {
        unit->effectCf[i] = 0;
    }
    return unit;
}

/* Runs the update and type-update hooks of each live, unsuspended unit. */
void x1_MAP_updateUnit(void) {
    MapUnitRecord *unit = x1_MapUnit;
    int i;

    for (i = 0; i < MAP_UNIT_COUNT; i++) {
        if (unit->serial >= 0 && !(unit->flags & MAP_UNIT_FLAG_SUSPENDED)) {
            x1_UnitStepBegin(unit);
            if (unit->update != NULL) {
                unit->update(unit);
            }
            if (unit->typeUpdate != NULL) {
                unit->typeUpdate(unit);
            }
            x1_UnitStepMark(unit);
        }
        unit++;
    }
}

/*
 * Draws one map unit: builds its transform from position, rotation and scale,
 * combined with a joint or root matrix of its parent when it has one, sets the
 * model's render state, then draws the model and calls the unit's draw hook.
 */
void x1_MAP_drawUnitAt(MapUnitRecord *unit) {
    Matrix4 place;
    Matrix4 joint;
    Matrix4 root;
    Matrix4 *matrices;
    int matrixIndex;
    NmlModel *model;
    int i;
    unsigned short *shadowPart;
    void (*draw)(MapUnitRecord *);
    float homogeneousZero;

    x1_xglMatrixStackUnit();
    x1_xglMatrixStackTrans(&unit->position.x);
    x1_xglMatrixStackRotX(unit->rotation.x);
    x1_xglMatrixStackRotY(unit->rotation.y);
    x1_xglMatrixStackRotZ(unit->rotation.z);
    x1_xglMatrixStackScale(&unit->scale.x);
    x1_xglMatrixStackSave(place);
    if (unit->parent_peer != 0) {
        /* The parent is the actor of a Chr (Unit.setParent). Its joint matrices are one 4 by 4 matrix per joint. */
        matrixIndex = unit->parentMatrixIndex;
        matrices = ((Actor *)unit->parent_peer)->jointMatrices;
        if (matrixIndex >= 0) {
            if (matrixIndex & MAP_PARENT_MATRIX_JOINT) {
                memcpy(joint, matrices[matrixIndex & MAP_PARENT_MATRIX_MASK], sizeof(Matrix4));
                homogeneousZero = 0.0f;
                joint[2][3] = homogeneousZero;
                joint[1][3] = homogeneousZero;
                joint[0][3] = homogeneousZero;
                x1_xglMatrixStackLoad(joint);
            } else {
                const Actor *holder = unit->parent_peer;

                /* The pose of a hidden character stops early. The console left its root at the identity then, so what
                 * the character holds went away with it (ST2510: a glass of juice). JNT_computeMatrix keeps the root,
                 * for a script can show the character again after the poses of a logic frame, in the same picture. */
                if ((holder->flags & ACTOR_FLAG_HIDDEN) != 0 &&
                    (holder->jointProducer.pending_output & 0x240) == 0x240) {
                    x1_xglMatrixUnit(root);
                } else {
                    memcpy(root, matrices[0], sizeof(Matrix4));
                }
                memcpy(joint, matrices[unit->parentMatrixIndex & MAP_PARENT_MATRIX_MASK], sizeof(Matrix4));
                homogeneousZero = 0.0f;
                joint[2][3] = homogeneousZero;
                joint[1][3] = homogeneousZero;
                joint[0][3] = homogeneousZero;
                root[2][3] = homogeneousZero;
                root[1][3] = homogeneousZero;
                root[0][3] = homogeneousZero;
                x1_xglMatrixStackLoad(root);
                x1_xglMatrixStackMul(joint);
            }
            x1_xglMatrixStackMul(place);
            x1_xglMatrixStackSave(place);
        }
    }
    model = unit->model;
    if (model != 0) {
        /* Model state and render settings, then the model entry itself. */
        if (!(unit->flags & 4)) {
            if (unit->resourceStatus != 0) {
                x1_nmlModelSetTexture(unit->resourceStatus);
            }
            x1_MDL_partsSetVisible((MdlHandle *)unit->modelBlock);
            x1_nmlModelSetPlace(&place);
            x1_nmlModelSetRenderLevel(unit->render_command);
            x1_nmlModelSetSortOffset((float)unit->sort_offset);
            if (unit->flags & MAP_UNIT_FLAG_CLIP) {
                x1_nmlModelSetClip(1);
            }
            i = 0;
            if (unit->shadow_map_count > 0) {
                shadowPart = unit->shadow_map_ids;
                do {
                    x1_nmlModelSetMapShadowParts(*shadowPart++);
                    i++;
                } while (i < unit->shadow_map_count);
            }
            switch (unit->texMapMode) {
            case 5: x1_nmlModelSetTexMap(1, unit->texMapSize, unit->texMapWeight); break;
            case 10: x1_nmlModelSetTexMap(0x40001, unit->texMapSize, unit->texMapWeight); break;
            case 6: x1_nmlModelSetTexMap(0x40003, unit->texMapSize, unit->texMapWeight); break;
            case 7: x1_nmlModelSetTexMap(0x10001, unit->texMapSize, unit->texMapWeight); break;
            case 8: x1_nmlModelSetTexMap(0x20001, unit->texMapSize, unit->texMapWeight); break;
            case 9: x1_nmlModelSetTexMap(0x30000, unit->texMapSize, unit->texMapWeight); break;
            }
            if (unit->filter_mode != 0) {
                x1_nmlModelSetToumei(1);
                x1_nmlModelSetZwrite(1);
                x1_nmlModelSetStencil(1);
                x1_nmlModelSetFilter(unit->filter_mode, unit->filterStart, unit->filterEnd);
                x1_nmlModelSetTransparency(unit->transparency);
                x1_nmlModelSetReflTransparency(unit->reflTransparency);
            }
            if (unit->flags & MAP_UNIT_FLAG_SHADOW_MAP) {
                x1_nmlModelSetShadowMapEntry();
            }
            X1_KEY_OWNER_UNIT(unit);
            /* The render services' own shadows: the unit casts where its own shadow is drawn. A unit
             * a character carries (Unit.setParent) is part of the character, casting where its
             * shadow is drawn and none on it. Unparented units only draw a shadow on PS2 for
             * texMapMode 5..10; mode 0 (skyboxes like MID_134, monitors, doors, room props) has no
             * shadow and must not cast one. */
            if (unit->parent_peer != 0) {
                Actor *root = (Actor *)unit->parent_peer;
                for (i = 0; i < 8 && root->parent != 0; i++) {
                    root = root->parent;
                }
                x1_nmlModelSetShadowCaster(root->shadow_kind, root->shadowSize);
                x1_key_group_actor(unit->parent_peer);
            } else if (unit->texMapMode >= 5 && unit->texMapMode <= 10) {
                x1_nmlModelSetShadowCaster(unit->texMapMode, unit->texMapSize);
            }
            x1_nmlModelEntry(model);
            X1_KEY_OWNER_END();
            x1_nmlModelGetGblPosition(&unit->globalPosition);
        }
        draw = unit->draw;
        if (draw != 0) {
            x1_xglMatrixStackPush();
            draw(unit);
            x1_xglMatrixStackPop(1);
        }
    }
}

/* Draws every unit with a nonnegative serial. */
void x1_MAP_drawUnit(void) {
    MapUnitRecord *unit = x1_MapUnit;
    int i;

    for (i = 0; i < MAP_UNIT_COUNT; i++) {
        if (unit->serial >= 0) {
            x1_MAP_drawUnitAt(unit);
        }
        unit++;
    }
}

/* Sets position->y to the ground height at x and z when the lookup finds ground. Otherwise y stays unchanged. */
void x1_MAP_getHeight(MapPosition *position) {
    float height = x1_UnduGet(position->x, position->z);
    int found = 1;

    if (height == GROUND_HEIGHT_NONE) {
        found = 0;
    }
    if (found) {
        position->y = height;
    }
}
