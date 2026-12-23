#include "common.h"
#include "main/TiDrawCollision.h"
#include "main/TiDrawJoint.h"
#include "main/TiMRPackage.h"
#include "main/TiMtnBlend.h"
#include "main/TiMotionSolver.h"
#include "main/TiPartsAnim.h"
#include "main/ti_dynamics_node.h"
#include "main/TiDynamicsColl.h"
#include "main/TiXacAnimCurve.h"
#include "main/nml_model_set.h"
#include "main/test_128.h"
#include "main/assert_fail.h"
#include "main/xgl_cur_matrix.h"
#include "main/xgl_cur_mul.h"
#include "main/xenoActor.h"
#include "main/act_3.h"
#include "main/xgl_2.h"
#include "main/xgl_studio.h"
#include "quadword.h"
#include "vu0_macro.h"

#include "shared.h"
#include "main/xgl_camera.h"
#include "main/pxy_packet_state.h"
#include "main/xgl_light.h"
#include "main/ytachi_test.h"

/* The PxyHeader of a motion pack is declared in main/pxy_packet_state.h. */
#include "main/xgl_vector_ops.h"
#include "main/xgl_thread.h"
#include "x2_frame.h"
#include "x2_step_audit.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

typedef struct PxyRange {
    unsigned char unmodeled_00[0x18];
    int count; /* 0x18: the same word as PxyPartRange.count */
} PxyRange;

typedef struct PxyGeometry {
    unsigned char unmodeled_00[0x20];
    u32 flags; /* 0x20: bit 0x100000 = casts a shadow */
    unsigned char unmodeled_24[0x70 - 0x24];
} PxyGeometry;

/* XenoHrc (the motion hierarchy, actor->pHrcData) is declared in main/xenoActor.h. */

#define XenoActorPack(a) ((PxyHeader *)(a)->rsrc[XAct_Rsrc_MDL])
#define XenoActorResource(a) ((TiHrcData *)(a)->rsrc[XAct_Rsrc_XHR])
#define XenoActorSlotTable(a, slot) ((OffsetTable *)(a)->rsrc[XAct_Rsrc_XAP + (slot)])
#define XenoActorTexture(a) ((TxyBlock *)(a)->rsrc[XAct_Rsrc_TEX])

/* Bits of XenoActor.flags. */
#define XENO_FLAG_FREEZE_A 0x1        /* XenoActorUpdateTree does not advance motion A */
#define XENO_FLAG_UNWRAP_A 0x2        /* motion A plays once: it does not loop at the end of its range */
#define XENO_FLAG_FREEZE_B 0x4        /* XenoActorUpdateTree does not advance motion B */
#define XENO_FLAG_UNWRAP_B 0x8        /* motion B plays once: it does not loop at the end of its range */
#define XENO_FLAG_BLEND_SWAPPED 0x10  /* the channel blend was swapped in; cleared when the mode is re-applied */
#define XENO_FLAG_RANGE_SET 0x40      /* a play range was set (XenoActorSetPlayRange) */
#define XENO_FLAG_CHANNEL_BIT20 0x80  /* either channel flag word has bit 0x20 set */
#define XENO_FLAG_DRAW_POINTS 0x100   /* XenoActorSetFocusTarget draws the focus joint points */
#define XENO_FLAG_RESET_CHANNEL 0x200 /* XenoActorUpdateTree restarts the channel */
#define XENO_FLAG_SHIFT_JOINTS 0x400  /* set by XenoActorRequestJointShift: XenoActorUpdateTree shifts the joint rows  \
                                       */
#define XENO_FLAG_SKIP_DELTA 0x800    /* set by XenoActorWrapRotation: next update only snapshots the joint rows */

/* colorIndex value meaning "no color"; XenoActorInit fills the 0x10-byte block at colorIndex with it. */
#define XENO_COLOR_INDEX_NONE 0xFF

/* PORT: see the poses of the pictures between two logic frames below. */
static void xenoPoseForget(const XenoActor *actor);
static void xenoStepForget(const XenoActor *actor);
static void xenoStepPoolReset(void);

int x2_XenoActorPoolCount = 48;
extern XenoActor *x2_XenoActorPool;

/* Size in bytes of one pool record. */

/* XenoActorPoolGet: pool record at index (records are 0x7F0 bytes apart), or 0 outside XenoActorPoolCount. */
XenoActor *x2_XenoActorPoolGet(int index) {
    if (index < 0 || index >= x2_XenoActorPoolCount) {
        return 0;
    }
    return (XenoActor *)((unsigned char *)x2_XenoActorPool + index * sizeof(XenoActor));
}

/* The built-in pool: the records and, behind them, the table of the active ones. */
#define XENO_ACTOR_DEFAULT_COUNT 0x30
static _Alignas(16) u8 xenoActorPoolBuffer[XENO_ACTOR_DEFAULT_COUNT * (sizeof(XenoActor) + sizeof(XenoActor *))];
/* The memory of the actor matrix heap (XenoActorInitHeap): expanded from the original's
 * 0x38000 bytes to cover larger 64-bit RgHeapBlock headers and pointer-bearing structs. */
static _Alignas(16) u8 xenoActorHeapBuffer[0x80000];
XenoActor *x2_XenoActorPool = (XenoActor *)xenoActorPoolBuffer;
XenoActor **x2_XenoActorActiveTable =
    (XenoActor **)(xenoActorPoolBuffer + XENO_ACTOR_DEFAULT_COUNT * sizeof(XenoActor));

/* XenoActorPoolInit: sets the pool base and count, builds the active table after the pool and inits every record. */
unsigned char *x2_XenoActorPoolInit(void *data, int size) {
    unsigned char *end;
    int i;
    XenoActor *record;
    XenoActor **slot;

    x2_XenoActorPoolCount = size;
    end = data;
    x2_XenoActorPool = (XenoActor *)end;
    end += size * sizeof(XenoActor);
    x2_XenoActorActiveTable = (XenoActor **)end;
    end += size * sizeof(XenoActor *);
    record = data;
    for (i = 0; i < x2_XenoActorPoolCount; i++) {
        x2_XenoActorInit(record++);
    }
    if (x2_XenoActorPoolCount > 0) {
        slot = x2_XenoActorActiveTable;
        i = x2_XenoActorPoolCount;
        do {
            *slot++ = 0;
        } while (--i);
    }
    x2_XenoActorInitHeap(xenoActorHeapBuffer, sizeof(xenoActorHeapBuffer));
    x2_XenoActorClearHoldFlag();
    xenoStepPoolReset();
    return end;
}

/* XenoActorPoolInitDefault: initializes the pool from the built-in buffer xenoActorPoolBuffer (0x30 records). */
void x2_XenoActorPoolInitDefault(void) {
    x2_XenoActorPoolInit(xenoActorPoolBuffer, 0x30);
}

const char x2_xenoActorAssertFile[16] = "xenoActor.euc.c";
extern unsigned char x2_xenoActorAssertExpr[];
int x2_XenoActorHoldFlag = 0;
unsigned char x2_xenoActorAssertExpr[8] = "pAct";

/* XenoActorInitHeap: initializes RG heap 5, the heap the actor matrices are allocated from, over the given memory
 * block. */
void x2_XenoActorInitHeap(void *memory, int size) {
    x2_InitRgHeap(x2_InstanceOfRgHeapById(5), memory, size);
}


/* Not in xenoActor.h: other files declare these two with different types. */

/* XenoActorInit: resets one record to its default state (slotIndex and mode -1, default channel values). */
void x2_XenoActorInit(XenoActor *actor) {
    TiMRPackage *handle = XenoActorMotionPack(actor);

    if (actor == 0) {
        return;
    }
    memset(actor, 0, sizeof(XenoActor));
    actor->itemCursorA = -1;
    actor->activeItem = -1;
    actor->itemCursorB = -1;
    actor->drawParam = 0.2f;
    actor->shadowType = 0;
    actor->radius = 0.3f;
    actor->requested_mode = -1;
    actor->slotIndex = -1;
    actor->shadowHeightC = 0.5f;
    actor->shadowHeightD = -1.0f;
    actor->position.w = 1.0f;
    actor->vector70.w = 1.0f;
    actor->alpha = 1.0f;
    actor->scale.w = 1.0f;
    actor->scale.z = 1.0f;
    actor->scale.y = 1.0f;
    actor->scale.x = 1.0f;
    actor->renderValue2 = 1.0f;
    actor->sweepSpeed = 1.0f;
    actor->clipPlaneValue2 = 1.0f;
    actor->clipPlaneValue3 = 1.0f;
    actor->modeValue4 = 1.0f;
    actor->modeValue3 = 0.0f;
    actor->clipPlaneValue = 0.0f;
    actor->sweepPhase = 0.0f;
    actor->clipPlaneCount = 0;
    actor->shadowHeightA = 0.0f;
    actor->shadowHeightB = 0.0f;
    actor->modeValue2 = 0.0f;
    actor->modeValue5 = 0.0f;
    actor->fadeRadius = 0.0f;
    memset(actor->colorIndex, XENO_COLOR_INDEX_NONE, 0x10);
    x2_tiMRPackageInit(handle);
    x2_tiMRPackageSetAnimData(handle, 0);
    memset(actor->geometryMask, 0xFF, sizeof(actor->geometryMask));
    x2_xglLightSetDefault((XglLightSet *)&actor->light);
    x2_UnduParamInit(&actor->collision);
}

/* XenoActorAlloc: takes the first free record from the pool, initializes it and adds it to the active table. */
XenoActor *x2_XenoActorAlloc(void) {
    unsigned int i;
    int slot;
    XenoActor *pool;
    XenoActor *actor = 0;

    for (i = 0; i < x2_XenoActorPoolCount; i++) {
        if (x2_XenoActorPool[i].attr == 0) {
            x2_XenoActorInit(&x2_XenoActorPool[i]);
            pool = x2_XenoActorPool;
            /* Never taken (actor is still 0 here); the original keeps this check, which
             * splits the pool reload from the attr store (gcse then shares the reload).
             * Real conditions tried in its place all change the code: "pool[i].attr != 0" (69 rows),
             * "pool == 0" (62 rows), "i >= XenoActorPoolCount" (92 rows); each is folded or reordered differently. */
            if (actor != 0) {
                return actor;
            }
            pool[i].attr = 1;
            for (slot = 0; slot < x2_XenoActorPoolCount; slot++) {
                if (x2_XenoActorActiveTable[slot] == 0) {
                    x2_XenoActorActiveTable[slot] = &pool[i];
                    break;
                }
            }
            x2_XenoActorPool[i].flags |= XENO_FLAG_RESET_CHANNEL;
            return &x2_XenoActorPool[i];
        }
    }
    return 0;
}

const char x2_xenoActorAssertExprDynamics[24] = "pAct->pDynamics != NIL";
const char x2_xenoActorAssertExprLocalMat[24] = "pAct->pLocalMat != NIL";
const char x2_xenoActorAssertExprGlobalMat[24] = "pAct->pGlobalMat != NIL";
const char x2_xenoActorAssertExprBlendMat[24] = "pAct->pBlendMat != NIL";
const char x2_xenoActorAssertExprPartsMat[16] = "pAct->pPartsMat";

/* XenoActorAllocMatrices: frees and reallocates the matrix buffers of a record from its resource, then rebuilds the
 * motion channel at 0x640. */
int x2_XenoActorAllocMatrices(XenoActor *actor) {
    TiHrcData *resource;
    TiMRPackage *package;
    TiOffsetEntry *entryA, *entryB;
    TiNodeTable *entryTableC;
    OffsetTable *tableA, *tableB;
    TiPamData *clampRange;
    PxyHeader *pack;

    /* PORT: the buffers of the pose kept for the pictures between two logic frames go. */
    xenoPoseForget(actor);
    xenoStepForget(actor);
    if (actor->pLocalMat != 0) {
        x2_RgHeapFree(actor->pLocalMat, x2_xenoActorAssertFile, 0xB5);
        actor->pLocalMat = 0;
    }
    if (actor->pGlobalMat != 0) {
        x2_RgHeapFree(actor->pGlobalMat, x2_xenoActorAssertFile, 0xB6);
        actor->pGlobalMat = 0;
    }
    if (actor->pBlendMat != 0) {
        x2_RgHeapFree(actor->pBlendMat, x2_xenoActorAssertFile, 0xB7);
        actor->pBlendMat = 0;
    }
    if (actor->pDynamics != 0) {
        x2_RgHeapFree(actor->pDynamics, x2_xenoActorAssertFile, 0xB8);
        actor->pDynamics = 0;
    }
    resource = XenoActorResource(actor);
    if (resource != 0) {
        entryA = (TiOffsetEntry *)actor->rsrc[XAct_Rsrc_3];
        tableA = XenoActorSlotTable(actor, 0);
        entryTableC = (TiNodeTable *)actor->rsrc[XAct_Rsrc_EntryTableC];
        entryB = (TiOffsetEntry *)actor->rsrc[XAct_Rsrc_SlotEntry];
        tableB = XenoActorSlotTable(actor, 5);
        actor->pLocalMat = x2_RgHeapAllocById(5, resource->transformCount << 6, x2_xenoActorAssertFile, 0xC7);
        actor->pGlobalMat = x2_RgHeapAllocById(5, resource->transformCount << 6, x2_xenoActorAssertFile, 0xC8);
        actor->pBlendMat = x2_RgHeapAllocById(5, resource->transformCount << 6, x2_xenoActorAssertFile, 0xC9);
        if (resource->dynamicsCount != 0) {
            actor->pDynamics = x2_RgHeapAllocById(5, resource->dynamicsCount * sizeof(TiDynamicsOut), x2_xenoActorAssertFile, 0xCD);
            if (actor->pDynamics == 0) {
                x2_assertFailed(x2_xenoActorAssertExprDynamics, x2_xenoActorAssertFile, 0xCE);
            }
        }
        if (actor->pLocalMat == 0) {
            x2_assertFailed(x2_xenoActorAssertExprLocalMat, x2_xenoActorAssertFile, 0xD3);
        }
        if (actor->pGlobalMat == 0) {
            x2_assertFailed(x2_xenoActorAssertExprGlobalMat, x2_xenoActorAssertFile, 0xD4);
        }
        if (actor->pBlendMat == 0) {
            x2_assertFailed(x2_xenoActorAssertExprBlendMat, x2_xenoActorAssertFile, 0xD5);
        }
        package = XenoActorMotionPack(actor);
        x2_tiMRPackageInit(package);
        x2_tiMRPackageSetLocalMat(package, actor->pLocalMat);
        x2_tiMRPackageSetGlobalMat(package, actor->pGlobalMat);
        x2_tiMRPackageSetBlendMat(package, actor->pBlendMat);
        x2_tiMRPackageSetHrcData(package, resource);
        x2_tiMRPackageSetAnimData(package, entryA);
        x2_tiMRPackageSetAnimTable(package, tableA);
        x2_tiMRPackageSetFaceAnimData(package, entryB);
        x2_tiMRPackageSetFaceAnimTable(package, tableB);
        x2_tiMRPackageSetEntryTableC(package, entryTableC);
        x2_tiMRPackageFillNodes(package, actor->pDynamics);
        x2_XenoActorSetMode(actor, 0);
        x2_XenoActorSetSelector(actor, 0);
    }
    clampRange = (TiPamData *)actor->rsrc[XAct_Rsrc_PAM];
    if (clampRange != 0) {
        pack = XenoActorPack(actor);
        if (pack != 0) {
            if (actor->pPartsMat != 0) {
                x2_RgHeapFree(actor->pPartsMat, x2_xenoActorAssertFile, 0xED);
            }
            actor->pPartsMat = x2_RgHeapAllocById(5, pack->geometryCount << 6, x2_xenoActorAssertFile, 0xEE);
            if (actor->pPartsMat == 0) {
                x2_assertFailed(x2_xenoActorAssertExprPartsMat, x2_xenoActorAssertFile, 0xF0);
            }
            package = XenoActorMotionPack(actor);
            x2_tiMRPackageInit(package);
            x2_tiMRPackageSetPartsMat(package, actor->pPartsMat);
            x2_tiMRPackageSetClampRange(package, clampRange);
        }
    }
    return 1;
}

/* XenoActorAttachChild: links a live child under a parent's child slots (0x5AC) and sets the child parent (0x5A4). */
int x2_XenoActorAttachChild(XenoActor *parent, XenoActor *child) {
    int i;

    if (parent != 0 && child != 0 && parent->attr != 0 && child->attr != 0 && child->parent == 0) {
        for (i = 0; i < 8; i++) {
            if (parent->children[i] == 0) {
                parent->children[i] = child;
                child->parent = parent;
                return 1;
            }
        }
    }
    return 0;
}

int x2_XenoActorAppendChildOnJoint(XenoActor *parent, XenoActor *child, int joint) {
    int i;
    if (parent != 0 && child != 0 && parent->attr != 0 && child->attr != 0 && child->parent == 0) {
        for (i = 0; i < 8; i++) {
            if (parent->children[i] == 0) {
                if (joint >= 0) {
                    child->overrideMatrix = parent->pMotionGlobalMat + joint;
                } else {
                    child->overrideMatrix = 0;
                }
                parent->children[i] = child;
                child->parent = parent;
                return 1;
            }
        }
    }
    return 0;
}

/* XenoActorAttachChildToJoint: finds the joint with the given id in the resource joint table and attaches the child
 * there. */
int x2_XenoActorAttachChildToJoint(XenoActor *actor, XenoActor *child, int jointId) {
    TiHrcData *resource = XenoActorResource(actor);
    TiHrcStatic *joints;
    int found;
    u32 i;
    if (resource == 0) {
        return 0;
    }
    if (resource->version < 2.4f) {
        if (jointId >= actor->pHrcData->staticCount) {
            return 0;
        }
        return x2_XenoActorAppendChildOnJoint(actor, child,
                                           actor->pHrcData->jointCount + actor->pHrcData->joint2Count +
                                               actor->pHrcData->skipCount + actor->pHrcData->dynamicsCount + jointId);
    }
    joints = (TiHrcStatic *)((unsigned char *)resource + resource->staticOffset);
    found = -1;
    for (i = 0; i < resource->staticCount; i++) {
        if (joints[i].id == jointId) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        return 0;
    }
    return x2_XenoActorAppendChildOnJoint(actor, child,
                                       actor->pHrcData->jointCount + actor->pHrcData->joint2Count +
                                           actor->pHrcData->skipCount + actor->pHrcData->dynamicsCount + found);
}

/* XenoActorAttachAtSlot: stores the slot index, attaches the child to parent and returns 1; 0 on bad arguments. */
int x2_XenoActorAttachAtSlot(XenoActor *parent, struct XenoActor *actor, int slotIndex) {
    if (parent != 0 && actor != 0 && slotIndex >= 0) {
        actor->slotIndex = slotIndex;
        x2_XenoActorAttachChild(parent, actor);
        return 1;
    }
    return 0;
}

int x2_XenoActorReleaseChild(XenoActor *parent, XenoActor *child) {
    int i;

    if (parent != 0 && child != 0 && parent->attr != 0 && child->attr != 0 && child->parent != 0) {
        for (i = 0; i < 8; i++) {
            if (parent->children[i] == child) {
                parent->children[i] = 0;
                child->slotIndex = -1;
                child->parent = 0;
                child->overrideMatrix = 0;
                return 1;
            }
        }
    }
    return 0;
}

/* XenoActorSetFlagAll: ORs a flag mask into the drawFlags of every live record.
   The pool count is read again after each change (the reload is in the original code). */
void x2_XenoActorSetFlagAll(int flag) {
    unsigned int i;
    unsigned int count = x2_XenoActorPoolCount;

    for (i = 0; i < count; i++) {
        if (x2_XenoActorPool[i].attr != 0) {
            x2_XenoActorPool[i].drawFlags |= flag;
            count = x2_XenoActorPoolCount;
        }
    }
}

/* Sets the blend length, in frames, of motion state A (XenoMotionState.blendFrames). */
void x2_XenoActorSetBlendFrames(struct XenoActor *actor, float value) {
    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x19F);
    }
    x2_tiMRStateSetBlendFrames(XenoActorMotionState(actor, 0), value);
}

/* Sets the blend length, in frames, of motion state B. */
void x2_XenoActorSetBlendFramesB(struct XenoActor *actor, float value) {
    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x1A9);
    }
    x2_tiMRStateSetBlendFrames(XenoActorMotionState(actor, 1), value);
}

/* Starts a blend of motion A (flag 2) that is local (flag 4 set). */
void x2_XenoActorSetBlendLocal(struct XenoActor *actor) {
    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x1B5);
    }
    x2_tiWordSetBits(&actor->motion[0].flags, 4);
    x2_tiWordSetBits(&actor->motion[0].flags, 2);
}

/* Starts a blend of motion A (flag 2) that is global (flag 4 cleared). */
void x2_XenoActorSetBlendGlobal(struct XenoActor *actor) {
    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x1C2);
    }
    x2_tiWordClearBits(&actor->motion[0].flags, 4);
    x2_tiWordSetBits(&actor->motion[0].flags, 2);
}

/* Starts a blend of motion B (flag 2) that is local (flag 4 set). */
void x2_XenoActorSetBlendLocalB(struct XenoActor *actor) {
    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x1CD);
    }
    x2_tiWordSetBits(&actor->motion[1].flags, 4);
    x2_tiWordSetBits(&actor->motion[1].flags, 2);
}

/* Starts a blend of motion B (flag 2) that is global (flag 4 cleared). */
void x2_XenoActorSetBlendGlobalB(struct XenoActor *actor) {
    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x1D8);
    }
    x2_tiWordClearBits(&actor->motion[1].flags, 4);
    x2_tiWordSetBits(&actor->motion[1].flags, 2);
}

void x2_XenoActorResetChannelFlags(struct XenoActor *actor) {
    x2_tiWordClearBits(&actor->motion[0].flags, 2);
    x2_tiWordClearBits(&actor->motion[0].flags, 0x40);
    x2_tiWordClearBits(&actor->motion[1].flags, 2);
    x2_tiWordClearBits(&actor->motion[1].flags, 0x40);
}

void x2_XenoActorClearChannel(XenoActor *actor) {
    x2_tiMRPackageSetAnimTable(XenoActorMotionPack(actor), 0);
    x2_tiMRPackageSetAnimData(XenoActorMotionPack(actor), 0);
}

/* XenoActorSetMode: sets the current mode (slot 0), clears the request and restarts channel 0x640 at the start (or end)
 * of the mode's range. */
void x2_XenoActorSetMode(XenoActor *actor, int mode) {
    TiOffsetEntry *entry;

    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x1F6);
    }
    actor->requested_mode = -1;
    actor->mode = mode;
    actor->slot = 0;
    x2_tiMRPackageSetAnimTableAndEntry(XenoActorMotionPack(actor), XenoActorSlotTable(actor, 0), mode);
    actor->flags &= ~XENO_FLAG_RANGE_SET;
    x2_tiWordClearBits(&actor->motion[0].flags, 8);
    x2_tiWordClearBits(&actor->motion[1].flags, 8);
    entry = actor->motionKeys[0];
    if (entry != 0) {
        if (actor->motion[0].speed < 0.0f) {
            actor->frame = entry->rangeMax;
        } else {
            actor->frame = entry->rangeMin;
        }
        x2_tiMRStateSetPosition(XenoActorMotionState(actor, 0), actor->frame);
        if (!(actor->flags & XENO_FLAG_BLEND_SWAPPED) && (actor->motion[0].flags & 2)) {
            x2_tiMtnBlendSwapLocal(XenoActorMotionPack(actor), &actor->motion[0].flags);
            x2_tiMtnBlendSwapGlobal(XenoActorMotionPack(actor), &actor->motion[0].flags);
            actor->flags |= XENO_FLAG_BLEND_SWAPPED;
        }
    }
}

void x2_XenoActorCheckMode(XenoActor *actor, int expected_mode) {
    if (actor->mode != expected_mode) {
        x2_XenoActorSetMode(actor, expected_mode);
    }
}

/* XenoActorSetPlayRange: sets the playback range and clamps the playback value into it. */
/* XenoActorSetPlayRange: marks the range as set (flag 0x40); when the play position lies outside [start, end] restarts
 * it from start, or from end when the motion runs backwards; then forwards the range to the state. */
void x2_XenoActorSetPlayRange(XenoActor *actor, int start, int end) {
    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x22F);
    }
    actor->flags |= XENO_FLAG_RANGE_SET;
    if (actor->frame < (float)start || (float)end < actor->frame) {
        if (actor->motion[0].speed < 0.0f) {
            actor->frame = (float)end;
        } else {
            actor->frame = (float)start;
        }
    }
    x2_tiMRStateSetRange(XenoActorMotionState(actor, 0), start, end);
}

void x2_XenoActorApplySourceValue(XenoActor *actor) {
    actor->frame = (f32)actor->motion[0].range[0];
    x2_XenoActorConvertSourceRecord(&actor->motion[0]);
}

/* XenoActorSetModeInSlot: like XenoActorSetMode, for one of the four mode slots (asserts slot < 4). */
void x2_XenoActorSetModeInSlot(XenoActor *actor, u32 slot, int mode) {
    TiOffsetEntry *entry;

    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x24D);
    }
    if (slot < 4) {
        actor->requested_mode = -1;
        actor->slot = slot;
        actor->mode = mode;
        x2_tiMRPackageSetAnimTableAndEntry(XenoActorMotionPack(actor), XenoActorSlotTable(actor, slot), mode);
        actor->flags &= ~XENO_FLAG_RANGE_SET;
        x2_tiWordClearBits(&actor->motion[0].flags, 8);
        x2_tiWordClearBits(&actor->motion[1].flags, 8);
        entry = actor->motionKeys[0];
        if (entry != 0) {
            if (actor->motion[0].speed < 0.0f) {
                actor->frame = entry->rangeMax;
            } else {
                actor->frame = entry->rangeMin;
            }
            x2_tiMRStateSetPosition(XenoActorMotionState(actor, 0), actor->frame);
            if (!(actor->flags & XENO_FLAG_BLEND_SWAPPED) && (actor->motion[0].flags & 2)) {
                x2_tiMtnBlendSwapLocal(XenoActorMotionPack(actor), &actor->motion[0].flags);
                x2_tiMtnBlendSwapGlobal(XenoActorMotionPack(actor), &actor->motion[0].flags);
                actor->flags |= XENO_FLAG_BLEND_SWAPPED;
            }
        }
    }
}

/*
 * Partial view of the xenoActor record: only the offsets this TU's claimed
 * functions touch are named (XenoActorSetSelector at +0x5CC..+0x7A4 and
 * XenoActorRefreshItems at +0x710 and +0x7A4). Gaps are unmodeled spans.
 */

typedef struct XenoActorItem {
    unsigned char unmodeled_00[0x04];
    f32 weight; /* +0x04 */
    unsigned char unmodeled_08[0x20 - 0x08];
    Vector4 payload; /* +0x20: the position tiDrawCollisionDrawObjectRing draws the ring at */
} XenoActorItem;

/* XenoActorSetSelector: stores the selector, reads the channel value and copies the entry value into cachedValue. */
void x2_XenoActorSetSelector(XenoActor *actor, int selector) {
    TiOffsetEntry *entry;

    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x27D);
    }
    actor->selector = selector;
    x2_tiMRPackageSelectFaceAnimEntry(XenoActorMotionPack(actor), selector);
    entry = actor->motionKeys[2];
    if (entry != 0) {
        f32 entryValue = entry->rangeMin;

        actor->cachedValue = entryValue;
        x2_tiMRStateSetPosition(XenoActorMotionState(actor, 1), entryValue);
        if (!(actor->flags & XENO_FLAG_BLEND_SWAPPED) && (actor->motion[1].flags & 2)) {
            x2_tiMtnBlendSwapLocal(XenoActorMotionPack(actor), &actor->motion[1].flags);
            x2_tiMtnBlendSwapGlobal(XenoActorMotionPack(actor), &actor->motion[1].flags);
            actor->flags |= XENO_FLAG_BLEND_SWAPPED;
        }
    }
}

void x2_XenoActorRequestMode(struct XenoActor *actor, int mode) {
    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x29A);
    }
    actor->requested_mode = mode;
}

int x2_XenoActorIsDone(struct XenoActor *actor) {
    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x2A5);
    }
    if ((actor->motion[0].flags & 8) != 0) {
        return 1;
    }
    return 0;
}

/* XenoActorUpdateLinkMatrix: when the actor has a link, rebuilds its position/rotation/scale block from the link's
 * joint row. */
void x2_XenoActorUpdateLinkMatrix(struct XenoActor *actor) {
    float block[9];
    u8 *linkRow;
    u8 *link;

    link = actor->link;
    if (link != 0) {
        linkRow = link + 0x50;
        x2_xacEvalTransform(block, &linkRow, actor->frame);
        actor->position.x = block[0];
        actor->position.y = block[1];
        actor->position.z = block[2];
        actor->rotation.x = block[3];
        actor->rotation.y = block[4];
        actor->rotation.z = block[5];
        actor->scale.x = block[6];
        actor->scale.y = block[7];
        actor->scale.z = block[8];
    }
}

/*
 * PORT: the poses of the pictures between two logic frames. A frame shorter than a logic frame
 * (zstep.h) shows each actor's pose at the part of the logic frame that its picture reaches
 * (x2_StepShown). The motion clocks, the blends between motions and the hair and coats stay the
 * logic's: the update of a logic frame keeps what it produced its pose from (xenoPoseKeep, before
 * x2_tiMRPackageUpdate): the package with the clock positions it posed, its local and world
 * matrices and the points of its dynamics as the update found them, and the state of the random
 * generator that the wind reads. A picture at r below 1 mixes the joints the update found (the
 * pose of the logic frame before) with the logic frame's own joints by r (xenoPoseMix): the original
 * only showed the poses of its logic frames, and the update run again for a moment between two
 * of them cannot follow them, since a blend between motions and the hair and coats advance by
 * whole logic frames (each logic frame started fast and ended slow). The animated parts are read
 * at the clocks' moment of r on the way from the positions that the logic frame before posed
 * (xenoPoseMoment). At r 1 the update runs again on a copy (the step check of X2_STEP_POSE) and
 * gives the logic frame's own pose. Nothing of the actor, of its buffers or of the random
 * generator changes; the matrices produced are those that the picture draws.
 *
 * A clock goes on from the logic frame before when the same motion data plays and the position
 * that the update posed is the one that the advance of the logic frame before left. A clock that
 * started over at the end of its range shows its way on to the limit it passed. Any other
 * position (a motion set again, a position that a script wrote) is a motion that begins: it
 * shows the logic frame's position at every r, its blend from the pose before going on with the
 * next logic frames.
 */
#define XENO_POSE_RECORDS 256
#define XENO_POSE_ARENA (6 * 1024 * 1024)
#define XENO_POSE_MATRICES_MAX 1024

typedef struct XenoPoseClock {
    const void *entry; /* the motion data that the state played */
    float from;        /* the position posed by the logic frame before */
    float frame;       /* the position posed by the logic frame */
    float after;       /* the position that the logic frame's advance left */
    float advance;     /* the advance of the logic frame: the speed times the global step */
    float lower, upper; /* the range that the advance wraps at */
    float wayAdvance, wayLower, wayUpper; /* the same of the logic frame before, for a way to a limit */
    unsigned char way;     /* 0: no way (shown at the logic frame's position), 1: along, 2: on to a limit */
    unsigned char wrapped; /* the logic frame's advance started the clock over */
} XenoPoseClock;

typedef struct XenoPoseRecord {
    XenoActor *actor;
    uint64_t logic;    /* the logic frame of the pose kept, ~0 for none */
    uint64_t cutLogic; /* the logic frame on which this actor snapped/cut, ~0 for none */
    TiMRPackage pack;
    int matrices, dynamics, parts;
    int place; /* the place matrix is kept */
    size_t at; /* the kept local and world matrices, points of the dynamics and place matrix */
    unsigned long long rand;
    XenoPoseClock clock[2];
} XenoPoseRecord;

static XenoPoseRecord xenoPoseRecords[XENO_POSE_RECORDS];
static int xenoPoseRecordCount;
static _Alignas(16) unsigned char xenoPoseArena[XENO_POSE_ARENA];
static size_t xenoPoseArenaUsed;
static uint64_t xenoPoseArenaLogic = ~(uint64_t)0;
static XenoMatrix xenoPoseLocal[XENO_POSE_MATRICES_MAX];
static TiDynamicsOut xenoPoseDynamics[XENO_POSE_MATRICES_MAX];

static XenoPoseRecord *xenoPoseFind(const XenoActor *actor) {
    int i;

    for (i = 0; i < xenoPoseRecordCount; i++) {
        if (xenoPoseRecords[i].actor == actor) {
            return &xenoPoseRecords[i];
        }
    }
    return 0;
}

/* An actor whose buffers are freed or made again forgets its pose. */
static void xenoPoseForget(const XenoActor *actor) {
    XenoPoseRecord *record = xenoPoseFind(actor);

    if (record != 0) {
        record->logic = ~(uint64_t)0;
        record->cutLogic = ~(uint64_t)0;
        memset(record->clock, 0, sizeof(record->clock));
    }
}

static XenoPoseRecord *xenoPoseRecordFor(XenoActor *actor, uint64_t logic) {
    XenoPoseRecord *record = xenoPoseFind(actor);
    int i;

    if (record != 0) {
        return record;
    }
    /* A record that no logic frame of the last two kept takes the actor. */
    for (i = 0; i < xenoPoseRecordCount; i++) {
        if (xenoPoseRecords[i].logic == ~(uint64_t)0 || xenoPoseRecords[i].logic + 1 < logic) {
            break;
        }
    }
    if (i == xenoPoseRecordCount) {
        if (xenoPoseRecordCount >= XENO_POSE_RECORDS) {
            return 0;
        }
        xenoPoseRecordCount++;
    }
    record = &xenoPoseRecords[i];
    memset(record, 0, sizeof(*record));
    record->actor = actor;
    record->logic = ~(uint64_t)0;
    record->cutLogic = ~(uint64_t)0;
    return record;
}

static int xenoPoseWasCut(const XenoActor *actor, uint64_t logic) {
    const XenoPoseRecord *record = xenoPoseFind(actor);

    return record != 0 && record->cutLogic == logic;
}

/* The clock of one state as the update poses it, against the same clock of the logic frame before. */
static void xenoPoseClockKeep(XenoPoseClock *clock, const TiMRState *state, const void *entry, int continuing) {
    const float frame = state->position;
    unsigned char way = 0;

    if (continuing && clock->entry == entry && frame == clock->after) {
        way = clock->wrapped ? 2 : 1;
    }
    clock->wayAdvance = clock->advance;
    clock->wayLower = clock->lower;
    clock->wayUpper = clock->upper;
    clock->from = clock->frame;
    clock->frame = frame;
    clock->entry = entry;
    clock->way = way;
    clock->after = frame;
    clock->advance = 0.0f;
    clock->wrapped = 0;
}

/* Keeps what the update of the logic frame produces the actor's pose from (see above). */
static void xenoPoseKeep(XenoActor *actor) {
    const uint64_t logic = x2_xglStepLogicFrame();
    TiMRPackage *pack = XenoActorMotionPack(actor);
    XenoPoseRecord *record;
    int matrices = 0, dynamics = 0, parts = 0, continuing;
    size_t bytes;

    if (!zstep_active() || x2_StepDrawRun) {
        return;
    }
    if (xenoPoseArenaLogic != logic) {
        xenoPoseArenaLogic = logic;
        xenoPoseArenaUsed = 0;
    }
    record = xenoPoseRecordFor(actor, logic);
    if (record == 0) {
        return;
    }
    if (actor->pHrcData != 0 && pack->localMat != 0 && pack->globalMat != 0) {
        matrices = (int)actor->pHrcData->numTransform;
        dynamics = (int)actor->pHrcData->dynamicsCount;
    }
    if (actor->pPamData != 0 && actor->pPartsMat != 0 && XenoActorPack(actor) != 0) {
        parts = XenoActorPack(actor)->geometryCount;
    }
    {
        const int continuingBefore = record->logic != ~(uint64_t)0 && record->logic + 1 == logic;
        const int cut = !continuingBefore || pack->solverPasses >= 2 || record->cutLogic == logic;

        if (cut) {
            record->cutLogic = logic;
        }
        continuing = !cut;
    }
    xenoPoseClockKeep(&record->clock[0], &pack->state_a, pack->entryA != 0 ? (const void *)pack->entryA : pack->pamData,
                      continuing);
    xenoPoseClockKeep(&record->clock[1], &pack->state_b, pack->entryB, continuing);
    record->logic = ~(uint64_t)0;
    bytes = ((size_t)matrices * 2 + (pack->placeMat != 0 ? 1 : 0)) * sizeof(XenoMatrix) +
            (size_t)dynamics * sizeof(TiDynamicsOut);
    if (matrices > XENO_POSE_MATRICES_MAX || dynamics > XENO_POSE_MATRICES_MAX || parts > XENO_POSE_MATRICES_MAX ||
        xenoPoseArenaUsed + bytes > XENO_POSE_ARENA) {
        return;
    }
    record->pack = *pack;
    record->matrices = matrices;
    record->dynamics = dynamics;
    record->parts = parts;
    record->at = xenoPoseArenaUsed;
    if (matrices > 0) {
        unsigned char *kept = xenoPoseArena + xenoPoseArenaUsed;
        const void *beforeGlobal = pack->globalMat;

        if ((actor->flags & XENO_FLAG_BLEND_SWAPPED) && pack->blendMat != 0 &&
            ((actor->motion[0].flags & 6) == 2 || (actor->motion[1].flags & 6) == 2)) {
            beforeGlobal = pack->blendMat;
        }
        memcpy(kept, pack->localMat, (size_t)matrices * sizeof(XenoMatrix));
        memcpy(kept + (size_t)matrices * sizeof(XenoMatrix), beforeGlobal, (size_t)matrices * sizeof(XenoMatrix));
        if (dynamics > 0) {
            memcpy(kept + (size_t)matrices * 2 * sizeof(XenoMatrix), pack->dynMat, (size_t)dynamics * sizeof(TiDynamicsOut));
        }
    }
    record->place = pack->placeMat != 0;
    if (record->place) {
        memcpy(xenoPoseArena + xenoPoseArenaUsed + bytes - sizeof(XenoMatrix), pack->placeMat, sizeof(XenoMatrix));
    }
    xenoPoseArenaUsed += bytes;
    record->rand = x2_xglRandStateGet();
    record->logic = logic;
}

/* What the advance of the logic frame did to one clock. */
static void xenoPoseClockAdvanced(XenoPoseClock *clock, const TiMRState *state, float before, float lower, float upper) {
    clock->after = state->position;
    clock->advance = state->speed * x2_xglStudioGetCamera2(0)->unknown_5f4;
    clock->lower = lower;
    clock->upper = upper;
    clock->wrapped = (clock->advance >= 0.0f && state->position < before) ||
                     (clock->advance < 0.0f && state->position > before);
}

/* After the update's advance of the clocks (x2_XenoActorUpdateTree). */
static void xenoPoseAdvanced(XenoActor *actor, int advancedA, float beforeA, int advancedB, float beforeB) {
    XenoPoseRecord *record;
    TiMRPackage *pack = XenoActorMotionPack(actor);

    if (!zstep_active() || x2_StepDrawRun || (record = xenoPoseFind(actor)) == 0 ||
        record->logic != x2_xglStepLogicFrame()) {
        return;
    }
    if (advancedA) {
        float lower = (float)pack->state_a.rangeMin, upper = (float)pack->state_a.rangeMax;

        if (pack->entryA == 0 && pack->pamData != 0) {
            lower = (float)pack->pamData->lowerLimit;
            upper = (float)pack->pamData->upperLimit;
        }
        xenoPoseClockAdvanced(&record->clock[0], &pack->state_a, beforeA, lower, upper);
    }
    if (advancedB) {
        xenoPoseClockAdvanced(&record->clock[1], &pack->state_b, beforeB, (float)pack->state_b.rangeMin,
                              (float)pack->state_b.rangeMax);
    }
}

/* The position of a clock that a picture at r shows (see above). */
float x2_XenoActorPoseMoment(int way, float from, float frame, float advance, float lower, float upper, float r) {
    float moment;

    if (r >= 1.0f || way == 0) {
        return frame;
    }
    if (way == 1) {
        return from + (frame - from) * r;
    }
    /* The clock started over: the way runs on to the limit it passed. */
    moment = from + advance * r;
    if (moment > upper) {
        moment = upper;
    }
    if (moment < lower) {
        moment = lower;
    }
    return moment;
}

static float xenoPoseMoment(const XenoPoseClock *clock, float r) {
    return x2_XenoActorPoseMoment(clock->way, clock->from, clock->frame, clock->wayAdvance, clock->wayLower,
                                  clock->wayUpper, r);
}

/* The pose kept for the logic frame logic, or none. */
static XenoPoseRecord *xenoPoseKept(const XenoActor *actor, uint64_t logic) {
    XenoPoseRecord *record = xenoPoseFind(actor);

    if (record == 0 || record->logic != logic) {
        return 0;
    }
    return record;
}

/* The length of a row of three. */
static float xenoRowLength(const float *row) {
    return sqrtf(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
}

/*
 * The joints at r between the pose before (the joints the logic frame's update found) and the
 * logic frame's pose: each axis of a joint's turn mixed and brought back to the length the two
 * poses give it, its place mixed. Lane w keeps the logic frame's values. The joints are the
 * model's own: the actor's place is mixed apart (xenoStepMatrixAt).
 */
static void xenoPoseMix(XenoMatrix *joints, const XenoMatrix *before, const XenoMatrix *logic, int count, float r) {
    int j, row, column;

    for (j = 0; j < count; j++) {
        const float (*a)[4] = before[j].m;
        const float (*b)[4] = logic[j].m;
        float (*m)[4] = joints[j].m;
        float lenA[3], lenB[3];
        int degenerate = 0;

        if (memcmp(a, b, sizeof(XenoMatrix)) == 0) {
            joints[j] = logic[j];
            continue;
        }
        for (row = 0; row < 3; row++) {
            lenA[row] = xenoRowLength(a[row]);
            lenB[row] = xenoRowLength(b[row]);
            if (lenA[row] <= 1.0e-6f || lenB[row] <= 1.0e-6f) {
                degenerate = 1;
                break;
            }
        }
        if (degenerate) {
            joints[j] = logic[j];
            continue;
        }
        for (row = 0; row < 3; row++) {
            const float length = lenA[row] + (lenB[row] - lenA[row]) * r;
            float mixed;

            for (column = 0; column < 3; column++) {
                m[row][column] = a[row][column] + (b[row][column] - a[row][column]) * r;
            }
            mixed = xenoRowLength(m[row]);
            if (mixed > 1.0e-6f) {
                const float scale = length / mixed;
                for (column = 0; column < 3; column++) {
                    m[row][column] *= scale;
                }
            }
            m[row][3] = b[row][3];
        }
        for (column = 0; column < 3; column++) {
            m[3][column] = a[3][column] + (b[3][column] - a[3][column]) * r;
        }
        m[3][3] = b[3][3];
    }
}

/* Produces the pose at r of a kept pose into joints (its count of matrices) and parts (its count of
 * part matrices, or null). Below r 1 the joints mix the pose before and the logic frame's pose
 * (logicJoints, xenoPoseMix): the original only showed the poses of its logic frames, and the update
 * run again for a moment between two of them cannot follow them (the blend of a motion and the
 * hair and coats advance by whole logic frames; split, each logic frame would start fast and end
 * slow). The animated parts are read at their moment of r. At r 1 the update of the logic frame
 * runs again on a copy (see above). */
static void xenoPoseSolve(const XenoPoseRecord *record, float r, XenoMatrix *joints, XenoMatrix *parts,
                          const XenoMatrix *logicJoints) {
    TiMRPackage pack = record->pack;
    const unsigned char *kept = xenoPoseArena + record->at;
    const size_t matrixBytes = (size_t)record->matrices * sizeof(XenoMatrix);
    const unsigned long long rand = x2_xglRandStateGet();
    XenoMatrix place;
    Matrix4 current;

    memcpy(current, x2_xglCurMatrix, sizeof(current));
    pack.state_a.position = xenoPoseMoment(&record->clock[0], r);
    pack.state_b.position = xenoPoseMoment(&record->clock[1], r);
    if (record->place) {
        memcpy(&place, kept + matrixBytes * 2 + (size_t)record->dynamics * sizeof(TiDynamicsOut), sizeof(place));
        pack.placeMat = (Matrix4 *)&place;
    }
    x2_xglRandStateSet(record->rand);
    if (record->matrices > 0 && joints != 0 && r < 1.0f && logicJoints != 0) {
        if (record->cutLogic == record->logic) {
            memcpy(joints, logicJoints, matrixBytes);
        } else {
            xenoPoseMix(joints, (const XenoMatrix *)(kept + matrixBytes), logicJoints, record->matrices, r);
        }
        pack.globalMat = (Matrix4 *)joints;
    } else if (record->matrices > 0 && joints != 0) {
        memcpy(xenoPoseLocal, kept, matrixBytes);
        memcpy(joints, kept + matrixBytes, matrixBytes);
        if (record->dynamics > 0) {
            memcpy(xenoPoseDynamics, kept + matrixBytes * 2, (size_t)record->dynamics * sizeof(TiDynamicsOut));
        }
        pack.localMat = (Matrix4 *)xenoPoseLocal;
        pack.globalMat = (Matrix4 *)joints;
        pack.dynMat = xenoPoseDynamics;
        x2_tiMRPackageUpdate(&pack);
    }
    if (record->parts > 0 && parts != 0) {
        x2_tiPartsAnimSamplePose((Matrix4 *)parts, &pack, record->parts);
    }
    x2_xglRandStateSet(rand);
    memcpy(x2_xglCurMatrix, current, sizeof(current));
}

/* XenoActorApplyRequestedMode: applies a pending mode request, then updates channel 0x640. */
void x2_XenoActorApplyRequestedMode(XenoActor *actor) {
    PxyHeader *pack;

    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x2CF);
    }
    if (actor->requested_mode >= 0 && x2_XenoActorIsDone(actor)) {
        x2_XenoActorSetBlendLocal(actor);
        x2_XenoActorSetMode(actor, actor->requested_mode);
        actor->requested_mode = -1;
    }
    if (actor->pHrcData != 0) {
        actor->flags &= ~XENO_FLAG_CHANNEL_BIT20;
        actor->channelMatrix = &actor->localMatrix;
    }
    /* PORT: what the pictures between two logic frames produce the pose again from. */
    xenoPoseKeep(actor);
    if (actor->pHrcData != 0) {
        x2_tiMRPackageUpdate(XenoActorMotionPack(actor));
        if ((actor->motion[0].flags & 0x20) || (actor->motion[1].flags & 0x20)) {
            actor->flags |= XENO_FLAG_CHANNEL_BIT20;
        }
    }
    if (actor->pPamData != 0 && (pack = XenoActorPack(actor)) != 0) {
        if (actor->pPartsMat == 0) {
            x2_assertFailed(x2_xenoActorAssertExprPartsMat, x2_xenoActorAssertFile, 0x2F4);
        }
        x2_tiPartsAnimSamplePose(actor->pPartsMat, XenoActorMotionPack(actor), pack->geometryCount);
    }
    actor->flags &= ~XENO_FLAG_BLEND_SWAPPED;
    x2_tiWordClearBits(&actor->motion[0].flags, 0x10);
}

/* xenoActorSlotRangeValid: 1 when the lower bound of entry idx of the slot's range table does not exceed its upper
 * bound. */
int x2_xenoActorSlotRangeValid(XenoActor *actor, int slot, unsigned int idx) {
    OffsetTable *table = XenoActorSlotTable(actor, slot);
    TiOffsetEntry *range;

    if (table == 0) {
        return 0;
    }
    if (idx >= table->count) {
        return 0;
    }
    /* offset read as *(base + idx): the indexed form swaps the addu operands */
    range = (TiOffsetEntry *)((unsigned char *)table + *(table->entryOffsets + idx));
    if (range->rangeMin <= range->rangeMax) {
        return 1;
    }
    return 0;
}

/* XenoActorSetHoldFlag: sets the global update hold XenoActorHoldFlag; XenoActorDoit skips every tree update while it
 * is set. */
void x2_XenoActorSetHoldFlag(void) {
    x2_XenoActorHoldFlag = 1;
}

/* XenoActorClearHoldFlag: clears the global update hold XenoActorHoldFlag; XenoActorPoolInit clears it when the pool is
 * built. */
void x2_XenoActorClearHoldFlag(void) {
    x2_XenoActorHoldFlag = 0;
}

const char x2_xenoActorAssertExprRelease[16] = "bRelease";
/* XenoActorRelease: frees the matrix buffers, removes the record from the active table and its parent, detaches its
 * children, then resets it. */
void x2_XenoActorRelease(XenoActor *actor) {
    int i, j;
    int found;
    XenoActor *parent;

    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x331);
    }
    /* PORT: the buffers of the pose kept for the pictures between two logic frames go. */
    xenoPoseForget(actor);
    xenoStepForget(actor);
    if (actor->pLocalMat != 0) {
        x2_RgHeapFree(actor->pLocalMat, x2_xenoActorAssertFile, 0x333);
        actor->pLocalMat = 0;
    }
    if (actor->pGlobalMat != 0) {
        x2_RgHeapFree(actor->pGlobalMat, x2_xenoActorAssertFile, 0x334);
        actor->pGlobalMat = 0;
    }
    if (actor->pBlendMat != 0) {
        x2_RgHeapFree(actor->pBlendMat, x2_xenoActorAssertFile, 0x335);
        actor->pBlendMat = 0;
    }
    if (actor->pPartsMat != 0) {
        x2_RgHeapFree(actor->pPartsMat, x2_xenoActorAssertFile, 0x336);
        actor->pPartsMat = 0;
    }
    if (actor->pDynamics != 0) {
        x2_RgHeapFree(actor->pDynamics, x2_xenoActorAssertFile, 0x337);
        actor->pDynamics = 0;
    }
    found = 0;
    for (i = 0; i < x2_XenoActorPoolCount; i++) {
        if (x2_XenoActorActiveTable[i] == actor) {
            x2_XenoActorActiveTable[i] = 0;
            found = 1;
            break;
        }
    }
    if (!found) {
        x2_assertFailed(x2_xenoActorAssertExprRelease, x2_xenoActorAssertFile, 0x353);
    }
    parent = actor->parent;
    if (parent != 0) {
        for (j = 0; j < 8; j++) {
            if (parent->children[j] == actor) {
                parent->children[j] = 0;
                break;
            }
        }
    }
    for (j = 0; j < 8; j++) {
        if (actor->children[j] != 0) {
            actor->children[j]->parent = 0;
        }
    }
    x2_XenoActorInit(actor);
}

/* XenoActorUpdateClipSweep (XenoActorUpdateClipSweep): advances the clip-plane sweep of an actor (phase at +0x150,
   direction at +0x154) and builds its clip plane pair (shadowA/shadowB) for the current shape state (+0x160). */
void x2_XenoActorUpdateClipSweep(XenoActor *actor) {
    float t;
    float scale;
    float speed;

    if (actor->clipPlaneCount == 0) {
        return;
    }
    speed = 0.0f;
    scale = 1.0f;
    actor->clipPlaneValue2 = scale;
    if (XenoActorPack(actor) != 0 && XenoActorPack(actor)->magic[0] == 'p' && XenoActorPack(actor)->magic[1] == 'x' &&
        XenoActorPack(actor)->magic[2] == 'y') {
        scale = XenoActorPack(actor)->sphere.w;
        if (speed < scale) {
            actor->clipPlaneValue2 = scale;
        }
    }
    speed = actor->sweepSpeed;
    actor->sweepPhase += __builtin_fabsf(speed) * 0.033333335f;
    if (speed < 0.0f) {
        if (actor->sweepPhase >= 1.0f) {
            actor->sweepPhase = 0.0f;
            actor->clipPlaneCount = 0;
        }
    }
    switch (actor->moveState) {
    case 0:
        if (speed < 0.0f) {
            speed = actor->sweepPhase * scale - scale * 0.5f;
        } else {
            speed = (1.0f - actor->sweepPhase) * scale - scale * 0.5f;
        }
        actor->clipPlaneB.y = actor->rotation.y;
        actor->clipPlaneA.z = speed;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.x = 0.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.y = 0.0f;
        x2_xglMatrixStackUnit();
        x2_xglMatrixStackRotY(actor->rotation.y);
        x2_xglMatrixStackMulVector(&actor->clipPlaneA, &actor->clipPlaneA);
        break;
    case 1:
        if (speed < 0.0f) {
            speed = actor->sweepPhase * scale - scale * 0.5f;
        } else {
            speed = (1.0f - actor->sweepPhase) * scale - scale * 0.5f;
        }
        actor->clipPlaneB.y = actor->rotation.y + 3.1415920f;
        actor->clipPlaneA.z = speed;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.x = 0.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.y = 0.0f;
        x2_xglMatrixStackUnit();
        x2_xglMatrixStackRotY(actor->rotation.y + 3.1415920f);
        x2_xglMatrixStackMulVector(&actor->clipPlaneA, &actor->clipPlaneA);
        break;
    case 2:
        t = (speed < 0.0f ? actor->sweepPhase : 1.0f - actor->sweepPhase) * scale * 2.0f;
        actor->clipPlaneB.x = -1.5707960f;
        actor->clipPlaneB.y = 0.0f;
        actor->clipPlaneA.y = t;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    case 3:
        t = (speed < 0.0f ? 1.0f - actor->sweepPhase : actor->sweepPhase) * scale * 2.0f;
        actor->clipPlaneB.x = 1.5707960f;
        actor->clipPlaneB.y = 0.0f;
        actor->clipPlaneA.y = t;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    case 4:
        t = (speed < 0.0f ? actor->sweepPhase : 1.0f - actor->sweepPhase) * scale * 2.0f;
        actor->clipPlaneB.x = -0.7853980f;
        actor->clipPlaneB.y = -1.5707960f;
        actor->clipPlaneA.y = t;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    case 5:
        t = (speed < 0.0f ? 1.0f - actor->sweepPhase : actor->sweepPhase) * scale * 2.0f;
        actor->clipPlaneB.x = 0.7853980f;
        actor->clipPlaneB.y = 1.5707960f;
        actor->clipPlaneA.y = t;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    case 6:
        t = (speed < 0.0f ? actor->sweepPhase : 1.0f - actor->sweepPhase) * scale * 2.0f;
        actor->clipPlaneB.x = -2.3561940f;
        actor->clipPlaneB.y = -1.5707960f;
        actor->clipPlaneA.y = t;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    case 7:
        t = (speed < 0.0f ? 1.0f - actor->sweepPhase : actor->sweepPhase) * scale * 2.0f;
        actor->clipPlaneB.x = 0.7853980f;
        actor->clipPlaneB.y = -1.5707960f;
        actor->clipPlaneA.y = t;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    default: break;
    }
    actor->clipPlaneB.y += actor->rotation.y;
    Vu0AddVectorXYZ(&actor->clipPlaneA, &actor->clipPlaneA, &actor->vector80);
    Vu0AddVectorXYZ(&actor->clipPlaneA, &actor->clipPlaneA, &actor->localMatrix.m[3]);
}
#define XENO_DRAW_CAMERA_FADE                                                                                          \
    0x4000000 /* camera-distance fade by alphaScale (root actors; children follow their parent) */

/* XenoActorUpdateCameraFade: fades the actor at +0x188 by its distance to the active camera. */
/* XenoActorUpdateCameraFade: fades the actor at +0x188 by its distance to the active camera. */
void x2_XenoActorUpdateCameraFade(XenoActor *actor) {
    XglCamera *camera;
    PxyHeader *pack;
    DoublewordAlignedVector4 target;
    DoublewordVector4 cameraPosition;
    float radius;
    float distance;
    float fadeEnd;

    camera = x2_xglStudioSelectGetActiveCamera(0);
    actor->alphaScale = 1.0f;
    if ((actor->drawFlags & XENO_DRAW_CAMERA_FADE) && camera != 0 && actor->parent == 0 &&
        (pack = XenoActorPack(actor)) != 0 && pack->magic[0] == 'p' && pack->magic[1] == 'x' && pack->magic[2] == 'y' &&
        (pack->flags & 0x81) == 0) {
        radius = pack->sphere.w;
        target = actor->position;
        cameraPosition = *(DoublewordVector4 *)&camera->travel.position;
        if (actor->fadeRadius != 0.0f) {
            radius = actor->fadeRadius;
        }
        Vu0AddVectorXYZ(&target, &target, &actor->vector80);
        target.w = 1.0f;
        distance = x2_xglPointLength(&cameraPosition.vector, &target);
        if (distance < radius) {
            actor->alphaScale = 0.0f;
        } else {
            fadeEnd = radius * 1.6f;
            if (distance < fadeEnd) {
                actor->alphaScale = 1.0f - zgs_console_div(fadeEnd - distance, fadeEnd - radius);
            }
        }
        if (actor->alphaScale < 0.0f) {
            actor->alphaScale = 0.0f;
        }
    }
}

/* XenoActor.flags bits: see the XENO_FLAG_* block after the XenoActor definition. */
#define XENO_DRAW_SOURCE_DIRTY 0x1000000

/* XenoActorUpdateTree: per-frame update of the actor and its child records (recursive). */
void x2_XenoActorUpdateTree(XenoActor *actor) {
    XenoHrc *table;
    XenoMatrix inverseMatrix;
    Vector4 delta;
    DoublewordAlignedVector4 scaled;
    Vector4 angles;
    Vector4 jointDelta;
    u32 i;
    int child;
    /* PORT: the advance of the clocks, for the poses between two logic frames. */
    int advancedA = 0, advancedB = 0;
    float beforeA, beforeB;

    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x47C);
    }
    if (actor != 0) {
        actor->sourceBlock = actor->position;
        actor->drawFlags &= ~XENO_DRAW_SOURCE_DIRTY;
        if (XenoActorPack(actor) != 0 && XenoActorPack(actor)->magic[0] == 'p' &&
            XenoActorPack(actor)->magic[1] == 'x' && XenoActorPack(actor)->magic[2] == 'y') {
            Vu0AddVectorXYZ(&actor->sourceBlock, &actor->sourceBlock, &XenoActorPack(actor)->sphere);
        }
        actor->renderValue += actor->renderValue2;
        x2_XenoActorUpdateLinkMatrix(actor);
        if (actor->pLocalMat != 0) {
            x2_XenoActorPushMatrix(actor);
            if (actor->pHrcData->dynamicsCount != 0 && (actor->flags & XENO_FLAG_SKIP_DELTA) == 0) {
                /* XenoMatrix is the actor's own view of the 4x4 matrix that xgl_2.h declares as the Matrix union. */
                x2_xglMatrixInverse((Matrix *)&inverseMatrix, (Matrix *)&actor->localMatrix);
                x2_xglVectorMulMat(&delta, inverseMatrix.m, &actor->previousPosition);
                delta.x *= 0.3f;
                delta.y *= 0.3f;
                delta.z *= 0.3f;
                QuadwordCopy(&angles, &actor->rotation);
                while (angles.x < 0.0f) {
                    angles.x += 6.2831855f;
                }
                while (angles.y < 0.0f) {
                    angles.y += 6.2831855f;
                }
                while (angles.z < 0.0f) {
                    angles.z += 6.2831855f;
                }
                scaled.z = actor->angle[2] - angles.z;
                scaled.x = actor->angle[0] - angles.x;
                scaled.y = actor->angle[1] - angles.y;
                x2_xglCurSetRotateZ(scaled.z);
                x2_xglCurMulRotateY(scaled.y);
                x2_xglCurMulRotateX(scaled.x);
                for (i = 0; i < actor->pHrcData->dynamicsCount; i++) {
                    x2_xglVectorAddXYZ_00292E38((Vector4 *)actor->jointRecords[i].rest,
                                             (Vector4 *)actor->jointRecords[i].rest, &delta);
                    x2_xglCurApplyVector(&jointDelta, &actor->jointRecords[i].translation.vector);
                    jointDelta.x = (jointDelta.x - actor->jointRecords[i].translation.vector.x) * 0.6f;
                    jointDelta.y = (jointDelta.y - actor->jointRecords[i].translation.vector.y) * 0.6f;
                    jointDelta.z = (jointDelta.z - actor->jointRecords[i].translation.vector.z) * 0.6f;
                    {
                        Vector4 *rest = (Vector4 *)actor->jointRecords[i].rest;

                        rest->x += jointDelta.x;
                        rest->y += jointDelta.y;
                        rest->z += jointDelta.z;
                        rest->w += jointDelta.w;
                    }
                }
                QuadwordCopy(&actor->previousPosition, &actor->position);
                QuadwordCopy(actor->angle, &angles);
            } else {
                actor->flags &= ~XENO_FLAG_SKIP_DELTA;
            }
            if (actor->flags & XENO_FLAG_RESET_CHANNEL) {
                x2_XenoActorResetChannelFlags(actor);
                actor->flags &= ~XENO_FLAG_RESET_CHANNEL;
            }
            x2_tiMRStateSetPosition(XenoActorMotionState(actor, 0), actor->frame);
            x2_tiMRStateSetPosition(XenoActorMotionState(actor, 1), actor->cachedValue);
            x2_XenoActorApplyRequestedMode(actor);
            if (actor->flags & XENO_FLAG_SHIFT_JOINTS) {
                x2_XenoActorShiftJoints(actor, 1, 1, 1, 1);
                actor->flags &= ~XENO_FLAG_SHIFT_JOINTS;
            }
            actor->vector80.x = actor->pMotionGlobalMat[1].m[3][0];
            actor->vector80.y = actor->pMotionGlobalMat[1].m[3][1];
            actor->vector80.z = actor->pMotionGlobalMat[1].m[3][2];
            actor->vector80.w = 1.0f;
        } else {
            /* Each arm resets the position with its own constants (kept in FPRs). */
            float zero;
            float one;

            if (actor->rsrc[XAct_Rsrc_PAM] != 0) {
                x2_tiMRStateSetPosition(XenoActorMotionState(actor, 0), actor->frame);
                x2_tiMRStateSetPosition(XenoActorMotionState(actor, 1), actor->cachedValue);
                x2_XenoActorApplyRequestedMode(actor);
                actor->flags &= ~XENO_FLAG_RESET_CHANNEL;
                zero = 0.0f;
                one = 1.0f;
                actor->vector80.z = zero;
                actor->vector80.y = zero;
                actor->vector80.x = zero;
                actor->vector80.w = one;
            } else {
                zero = 0.0f;
                one = 1.0f;
                actor->vector80.z = zero;
                actor->vector80.y = zero;
                actor->vector80.x = zero;
                actor->vector80.w = one;
            }
        }
        actor->sourceBlock = actor->position;
        beforeA = actor->motion[0].frame;
        beforeB = actor->motion[1].frame;
        if ((actor->pHrcData != 0 && (actor->motionKeys[0] != 0 || actor->motionKeys[1] != 0)) ||
            actor->rsrc[XAct_Rsrc_PAM] != 0) {
            actor->sourceBlock = actor->vector80;
            x2_xglVectorScaleXYZ(&scaled, &actor->sourceBlock, zgs_console_div(1.0f, actor->scale.x));
            scaled.w = 1.0f;
            x2_xglVectorMulMat(&actor->sourceBlock, actor->localMatrix.m, &scaled);
            QuadwordCopy(&scaled, &actor->sourceBlock);
            /* Written back through the doubleword union view of the block. */
            ((DoublewordVector4 *)&actor->sourceBlock)->vector = scaled;
            if ((actor->flags & XENO_FLAG_FREEZE_A) == 0) {
                advancedA = 1;
                if (actor->flags & XENO_FLAG_UNWRAP_A) {
                    x2_tiMRPackageAdvanceAnimUnwrapped(XenoActorMotionPack(actor));
                } else {
                    x2_tiMRPackageAdvanceAnim(XenoActorMotionPack(actor));
                }
                actor->frame = actor->motion[0].frame;
            }
        }
        if (actor->pHrcData != 0 && (actor->motionKeys[2] != 0 || actor->motionKeys[3] != 0) &&
            (actor->flags & XENO_FLAG_FREEZE_B) == 0) {
            advancedB = 1;
            if (actor->flags & XENO_FLAG_UNWRAP_B) {
                x2_tiMRPackageAdvanceFaceAnimUnwrapped(XenoActorMotionPack(actor));
            } else {
                x2_tiMRPackageAdvanceFaceAnim(XenoActorMotionPack(actor));
            }
            actor->cachedValue = actor->motion[1].frame;
        }
        xenoPoseAdvanced(actor, advancedA, beforeA, advancedB, beforeB);
        x2_XenoActorUpdateClipSweep(actor);
        x2_XenoActorUpdateCameraFade(actor);
    }
    for (child = 0; child < 8; child++) {
        if (actor->children[child] != 0) {
            x2_XenoActorUpdateTree(actor->children[child]);
        }
    }
}

/* RGBA colours of the collision ring of an item, idle and active (tiDrawCollisionDrawObjectRing). */
u32 x2_XenoActorItemRingColorIdle[4] = {96, 170, 96, 255};
u32 x2_XenoActorItemRingColorActive[4] = {204, 255, 170, 255};

/* XenoActorRefreshItems: draws each table item; the active item uses its own text. */
void x2_XenoActorRefreshItems(XenoActor *actor) {
    XenoHrc *table;
    XenoActorItem *item;
    u32 itemIndex;

    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x52E);
    }
    table = actor->pHrcData;
    itemIndex = 0;
    if (table != 0) {
        item = (XenoActorItem *)((unsigned char *)table + table->dataOffset);
        if (table->count != 0) {
            do {
                f32 weight = item->weight;

                if (actor->activeItem == itemIndex) {
                    x2_tiDrawCollisionDrawObjectRing(&item->payload, x2_XenoActorItemRingColorActive, weight);
                } else {
                    x2_tiDrawCollisionDrawObjectRing(&item->payload, x2_XenoActorItemRingColorIdle, weight);
                }
                itemIndex++;
                item++;
            } while (itemIndex < actor->pHrcData->count);
        }
        actor->activeItem = -1;
    }
}

/* XenoActorMulMatrix: multiplies a matrix by the actor override or local matrix when its channel is active. */
int x2_XenoActorMulMatrix(struct XenoActor *actor, int nodeKey, Matrix4 matrix, int useBaseMatrix) {
    int result;

    result = x2_tiMRPackageGetNodeMatrix(XenoActorMotionPack(actor), nodeKey, matrix, useBaseMatrix);
    if (result != 0) {
        if (actor->overrideMatrix != 0) {
            x2_xglMatrixMul(matrix, matrix, actor->overrideMatrix);
        } else {
            x2_xglMatrixMul(matrix, matrix, actor->localMatrix.m);
        }
        result = 1;
    }
    return result;
}

/* XenoActorMulVector: multiplies a vector by the actor override or local matrix when its channel is active. */
int x2_XenoActorMulVector(struct XenoActor *actor, int nodeKey, Vector4 *vector, int apply) {
    int result;

    result = x2_tiMRPackageGetNodePoint(XenoActorMotionPack(actor), nodeKey, vector, apply);
    if (result != 0) {
        if (actor->overrideMatrix != 0) {
            x2_xglVectorMulMat(vector, actor->overrideMatrix, vector);
        } else {
            x2_xglVectorMulMat(vector, actor->localMatrix.m, vector);
        }
        result = 1;
    }
    return result;
}

/* XenoActorPushMatrix: builds the actor transform on the matrix stack (translation, rotations, scale and offset of the
   actor or its parent), saves it in the local matrix and concatenates the override matrix; a slot of 2 or more
   additionally multiplies by the parent's joint matrices. */
void x2_XenoActorPushMatrix(XenoActor *actor) {
    XenoActor *source;
    XenoMatrix *local = &actor->localMatrix;
    XenoMatrix *matrices;
    PxyHeader *pack;

    source = actor->parent;
    x2_xglMatrixStackUnit();
    if (source == 0) {
        source = actor;
    }
    x2_xglMatrixStackTrans(&source->position);
    x2_xglMatrixStackRotZ(source->rotation.z);
    x2_xglMatrixStackRotY(source->rotation.y);
    x2_xglMatrixStackRotX(source->rotation.x);
    x2_xglMatrixStackScale(&source->scale);
    x2_xglMatrixStackTrans(&source->vector70);
    x2_xglMatrixStackSave(local->m);
    if (actor->overrideMatrix != 0) {
        x2_xglMatrixMul(local->m, local->m, actor->overrideMatrix);
    }
    if (actor->slotIndex >= 2 && actor->parent != 0 && actor->parent->pMotionGlobalMat != 0) {
        pack = XenoActorPack(actor->parent);
        x2_xglMatrixStackLoad(local->m);
        x2_xglMatrixStackMul(actor->parent->pMotionGlobalMat[actor->slotIndex].m);
        x2_xglMatrixStackMul(((XenoMatrix *)((unsigned char *)pack + pack->jointMatrixOffset))[actor->slotIndex - 2].m);
        x2_xglMatrixStackSave(local->m);
    }
}

void x2_XenoActorSetSolverPasses(struct XenoActor *actor, int value) {
    x2_tiMRPackageSetSolverPasses(XenoActorMotionPack(actor), value);
}

void x2_XenoActorSetVectorUniform(XenoActor *actor, float value) {
    x2_tiMRPackageSetVectorUniform(XenoActorMotionPack(actor), value);
}

void x2_XenoActorSetVector(XenoActor *actor, float x, float y, float z) {
    x2_tiMRPackageSetVector(XenoActorMotionPack(actor), x, y, z);
}

const char x2_xenoActorAssertExprMotionPackHrcData[32] = "pAct->motionPack.pHrcData";
const char x2_xenoActorAssertExprMotionPackGlobalMat[32] = "pAct->motionPack.pGlobalMat";
const char x2_xenoActorAssertExprJointMatrixCount[72] =
    "pAct->motionPack.pHrcData->numTransform - 2 >= pPxyHead->nJointMatrix";
const char x2_xenoActorAssertExprMotionPackPamData[40] = "pAct->motionPack.pPamData";

/* actor->drawFlags bits tested by XenoActorDrawMotion; names with a number are set elsewhere and not recovered yet. */
#define XENO_DRAW_COLOR 0x1     /* apply the color block and tint */
#define XENO_DRAW_SKIP_ONCE 0x2 /* cleared on the draw that is skipped */
#define XENO_DRAW_HIDDEN 0x4
#define XENO_DRAW_LIGHT 0x8
#define XENO_DRAW_LIGHT_SOURCE 0x10 /* use sourceLight, refreshed from lightSource */
#define XENO_DRAW_LIGHT_ACTIVE 0x20 /* the light has positive intensity */
#define XENO_DRAW_FOCUS_PENDING 0x40
#define XENO_DRAW_OFFSET_B 0x80
/* XENO_DRAW_FOCUS_LOCKED (0x100) is declared in main/xenoActor.h. */
#define XENO_DRAW_AFTER_POSITION                                                                                       \
    0x200 /* named by its slot in XenoActorDrawMotion: the render-state call (pxyRequestForcedVisibility) after the    \
             model position is set */
#define XENO_DRAW_NO_TREE_UPDATE 0x400 /* XenoActorDoit skips this root actor */
#define XENO_DRAW_ALPHA 0x10000
#define XENO_DRAW_RENDER_2 0x20000 /* adds render flag 2 */
#define XENO_DRAW_SHADOW_PROJECT 0x40000
#define XENO_DRAW_SHADOW_STENCIL 0x80000
#define XENO_DRAW_AFTER_LIGHT 0x100000 /* render-state call (nmlModelSetDropPass) right after the light block */
#define XENO_DRAW_PRE_VISIBILITY                                                                                       \
    0x200000 /* render-state call (nmlModelSetShadowMapEntry) before the visibility mask is submitted */
#define XENO_DRAW_SOURCE                                                                                               \
    0x800000 /* the bit TiWater sets on its source actor; pxySetSourceDrawPass runs before the visibility submit */
#define XENO_DRAW_POST_FIRST 0x2000000 /* first render-state call (pxySetShadowFirstPass) of the shadow/focus block */
#define XENO_DRAW_TRANSLUCENT                                                                                          \
    0x8000000 /* draws the actor translucent (xenoActor.h); pxySetFogWhite in the shadow/focus block */
#define XENO_DRAW_MODEL_HIDDEN 0x10000000 /* set when pxyIsModelHidden() reports the pack's model hidden */
/* Any of these (or a shadow count) enters the shadow/focus block. */
#define XENO_DRAW_POST_MASK 0xA0C01C0
#define XENO_RENDER_FLAG_2 2
/* XenoActorDrawMotion: draws the motion pack (HRC, global matrices and PAM data) of the actor. */
/*
 * PORT: the actors as the draws of the last logic frame found them. A draw run between two logic
 * frames (x2_StepDrawRun) draws each actor from the copy that the logic frame's draw of it kept,
 * in the order of the logic frame's draws, and then gives the actor back what the logic frame
 * left: what a draw takes once (a skip, a draw state, a held focus, the stencil planes) is taken
 * again, and what the logic frame changed after the draw does not show before the next one. The
 * copies are kept while frames can be shorter than a logic frame, and emptied when the actors of
 * the next logic frame are drawn (x2_XenoActorDisp).
 *
 * The form of an actor is shown at the part of the logic frame that the picture reaches
 * (x2_StepShown). The logic frame's draw keeps the actor's matrix that it drew with and the place
 * of its root. A picture at r below 1 shows the actor's matrix on its way from the one of the logic
 * frame before to the logic frame's (the place and the size along a line, the turn along the
 * shorter arc between the two turns), and the pose of its joints and animated parts that the
 * animation library produces again for r (xenoPoseSolve above): the matrices of that pose replace
 * the logic frame's for the draw, and the root takes its place from them. At r 1 the form is the
 * logic frame's own. An actor is shown at once in its new form when the logic frame before did not
 * draw it with the same model and the same count of matrices, when the frames before were whole
 * logic frames, or when its move is far larger than its move in the logic frame before (twice it
 * and a small step more), as an actor that is set down elsewhere.
 */
#define XENO_TICK_DRAW_COPIES 256
/* Fields of XenoActor that xenoActorDrawMotionBody and its helpers can mutate during a draw. */
typedef struct XenoActorDrawSaved {
    int drawFlags;
    XenoMatrix localMatrix;
    AlignedVector4 vector80;
    float focusX;
    float focusY;
    u32 visibility[8];
    u32 geometryMask[8];
    XenoMatrix *pMotionGlobalMat;
    void *pPartsMat;
    void (*state)(int, int);
    short itemCursorA;
    short itemCursorB;
    short activeItem;
    unsigned char hasGeometryMask;
    unsigned char hasSourceLight;
    XenoLight sourceLight;
} XenoActorDrawSaved;

static XenoActorDrawSaved xenoTickDrawCopies[XENO_TICK_DRAW_COPIES];
static XenoActor *xenoTickDrawActors[XENO_TICK_DRAW_COPIES];

static void xenoActorSaveDrawFields(XenoActorDrawSaved *saved, const XenoActor *actor, int forceSourceLight) {
    saved->drawFlags = actor->drawFlags;
    saved->localMatrix = actor->localMatrix;
    saved->vector80 = actor->vector80;
    saved->focusX = actor->focusX;
    saved->focusY = actor->focusY;
    memcpy(saved->visibility, actor->visibility, sizeof(saved->visibility));
    saved->pMotionGlobalMat = actor->pMotionGlobalMat;
    saved->pPartsMat = actor->pPartsMat;
    saved->state = actor->state;
    saved->itemCursorA = actor->itemCursorA;
    saved->itemCursorB = actor->itemCursorB;
    saved->activeItem = actor->activeItem;
    saved->hasGeometryMask = actor->clipPlaneCount != 0 ? 1 : 0;
    if (saved->hasGeometryMask) {
        memcpy(saved->geometryMask, actor->geometryMask, sizeof(saved->geometryMask));
    }
    saved->hasSourceLight =
        (forceSourceLight || (actor->parent == 0 && (actor->drawFlags & XENO_DRAW_LIGHT) &&
                              (actor->drawFlags & XENO_DRAW_LIGHT_SOURCE)))
            ? 1
            : 0;
    if (saved->hasSourceLight) {
        saved->sourceLight = actor->sourceLight;
    }
}

static void xenoActorRestoreDrawFields(XenoActor *actor, const XenoActorDrawSaved *saved) {
    actor->drawFlags = saved->drawFlags;
    actor->localMatrix = saved->localMatrix;
    actor->vector80 = saved->vector80;
    actor->focusX = saved->focusX;
    actor->focusY = saved->focusY;
    memcpy(actor->visibility, saved->visibility, sizeof(actor->visibility));
    actor->pMotionGlobalMat = saved->pMotionGlobalMat;
    actor->pPartsMat = saved->pPartsMat;
    actor->state = saved->state;
    actor->itemCursorA = saved->itemCursorA;
    actor->itemCursorB = saved->itemCursorB;
    actor->activeItem = saved->activeItem;
    if (saved->hasGeometryMask) {
        memcpy(actor->geometryMask, saved->geometryMask, sizeof(actor->geometryMask));
    }
    if (saved->hasSourceLight) {
        actor->sourceLight = saved->sourceLight;
    }
}
static int xenoTickDrawCount;
static int xenoTickDrawCursor;
static uint64_t xenoTickDrawLogic = ~(uint64_t)0;

#define XENO_STEP_MATRICES 16384
#define XENO_STEP_PLACE 8.0f
#define XENO_STEP_JOINTS_MAX 1024

typedef struct XenoStepForm {
    const void *pack;
    const XenoActor *parent;
    int slotIndex;
    const void *overrideMatrix;
    XenoMatrix local;
    Vector4 root;
    Vector4 position;
    float rotationY;
    float renderValue;
    int joints, parts;
    /* The same actor's form in the logic frame before, or -1 when it is shown at once. */
    int before;
    float move;
    /* What the actor held before its form at r was put in, given back after the draw. */
    XenoMatrix *logicJoints;
    void *logicParts;
    int shown;
    int skipped;
    /* Interpolated pose kept from xenoStepShow for the shadow pass (x2_ACT_DrawShadow). */
    XenoMatrix shownLocal;
    Vector4 shownRoot;
    Vector4 shownPosition;
    float shownRotationY;
    XenoMatrix *shownJoints;
    int shadowValid;
} XenoStepForm;

/* Two banks: the forms of the logic frame and of the logic frame before. */
static XenoStepForm xenoStepForms[2][XENO_TICK_DRAW_COPIES];
static XenoActor *xenoStepActors[2][XENO_TICK_DRAW_COPIES];
static unsigned char xenoStepPaired[XENO_TICK_DRAW_COPIES];
static int xenoStepCount[2];
static int xenoStepBank;
static int xenoStepPrevCursor;
/* The matrices of the forms shown by the draws of a frame, one pool per frame in turn so that
 * the pool the frame before drew with is not written while that frame may still be read. */
static XenoMatrix xenoStepShown[2][XENO_STEP_MATRICES];
/* The poses that the pose check produces again. */
static XenoMatrix xenoPoseAuditJoints[XENO_POSE_MATRICES_MAX];
static XenoMatrix xenoPoseAuditParts[XENO_POSE_MATRICES_MAX];
static int xenoStepShownCount;
static int xenoStepShownPool;
static unsigned int xenoStepChecks;

/* A new logic frame draws its actors: the forms of the one before become the forms before. */
static void xenoStepLogicBegin(uint64_t logic, uint64_t before) {
    xenoStepBank ^= 1;
    xenoStepCount[xenoStepBank] = 0;
    xenoStepPrevCursor = 0;
    xenoStepShownPool ^= 1;
    xenoStepShownCount = 0;
    memset(xenoStepPaired, 0, sizeof(xenoStepPaired));
    /* Forms of a logic frame that is not the one just before pair with nothing. */
    if (before == ~(uint64_t)0 || logic != before + 1) {
        xenoStepCount[xenoStepBank ^ 1] = 0;
    }
}

static float xenoStepDistance(const float a[4], const float b[4]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];

    return sqrtf(dx * dx + dy * dy + dz * dz);
}

/* Keeps the form of an actor that the logic frame draws; the copy of the actor has index index. */
static void xenoStepKeep(XenoActor *actor, int index) {
    XenoStepForm *form = &xenoStepForms[xenoStepBank][index];
    const int other = xenoStepBank ^ 1;
    int i, j;

    xenoStepActors[xenoStepBank][index] = actor;
    xenoStepCount[xenoStepBank] = index + 1;
    form->pack = XenoActorPack(actor);
    form->parent = actor->parent;
    form->slotIndex = actor->slotIndex;
    form->overrideMatrix = actor->overrideMatrix;
    form->local = actor->localMatrix;
    form->root = actor->vector80;
    form->position = actor->position;
    form->rotationY = actor->rotation.y;
    form->renderValue = actor->renderValue;
    form->joints = 0;
    form->parts = 0;
    form->before = -1;
    form->move = 0.0f;
    form->skipped = 1;
    form->shownJoints = 0;
    form->shadowValid = 0;
    if (actor->pHrcData != 0 && actor->pMotionGlobalMat != 0) {
        form->joints = (int)actor->pHrcData->numTransform;
    }
    if (actor->pPamData != 0 && actor->pPartsMat != 0 && form->pack != 0) {
        form->parts = ((const PxyHeader *)form->pack)->geometryCount;
    }
    if ((actor->drawFlags & (XENO_DRAW_SKIP_ONCE | XENO_DRAW_HIDDEN)) != 0) {
        return;
    }
    /* The same actor drawn by the logic frame before, in the order of the draws. */
    for (i = 0; i < xenoStepCount[other]; i++) {
        j = (xenoStepPrevCursor + i) % xenoStepCount[other];
        if (xenoStepActors[other][j] == actor && !xenoStepPaired[j] && !xenoStepForms[other][j].skipped) {
            break;
        }
    }
    if (i >= xenoStepCount[other]) {
        return;
    }
    xenoStepPaired[j] = 1;
    xenoStepPrevCursor = j + 1;
    {
        const XenoStepForm *old = &xenoStepForms[other][j];

        if (old->pack == form->pack && old->joints == form->joints && old->parts == form->parts &&
            old->parent == form->parent && old->slotIndex == form->slotIndex &&
            old->overrideMatrix == form->overrideMatrix) {
            /* Paired for now; the move decides once the draw has made the actor's matrix. */
            form->before = j;
        }
    }
}

static const XenoStepForm *xenoStepFindCurrentForm(const XenoActor *actor, int limit) {
    int k;

    if (actor == 0) {
        return 0;
    }
    if (limit > xenoStepCount[xenoStepBank]) {
        limit = xenoStepCount[xenoStepBank];
    }
    for (k = limit - 1; k >= 0; k--) {
        if (xenoStepActors[xenoStepBank][k] == actor) {
            return &xenoStepForms[xenoStepBank][k];
        }
    }
    return 0;
}

static int xenoStepCanAttachFromParent(const XenoActor *actor, const XenoStepForm *parentForm) {
    const XenoActor *parent = actor->parent;

    return parent != 0 && parentForm != 0 && parentForm->shadowValid && parent->parent == 0 &&
           parent->overrideMatrix == 0 && parent->slotIndex < 2;
}

/* Rebuilds an attached child's localMatrix from its parent's interpolated transform and joints at r,
 * matching x2_XenoActorPushMatrix. */
static void xenoStepAttachFromParent(XenoActor *actor, const XenoStepForm *parentForm) {
    XenoActor *parent = actor->parent;

    actor->localMatrix = parentForm->shownLocal;
    if (actor->overrideMatrix != 0) {
        XenoMatrix *overrideMat = (XenoMatrix *)actor->overrideMatrix;

        if (parentForm->logicJoints != 0 && parentForm->shownJoints != 0 && parentForm->joints > 0) {
            const uintptr_t base = (uintptr_t)parentForm->logicJoints;
            const uintptr_t ptr = (uintptr_t)overrideMat;
            const uintptr_t span = (uintptr_t)parentForm->joints * sizeof(XenoMatrix);

            if (ptr >= base && ptr < base + span && (ptr - base) % sizeof(XenoMatrix) == 0) {
                overrideMat = &parentForm->shownJoints[(ptr - base) / sizeof(XenoMatrix)];
            }
        }
        x2_xglMatrixMul(actor->localMatrix.m, actor->localMatrix.m, overrideMat->m);
    }
    if (actor->slotIndex >= 2 && parent->pMotionGlobalMat != 0) {
        PxyHeader *pack = XenoActorPack(parent);
        XenoMatrix *parentJoints = (parentForm->shownJoints != 0 && actor->slotIndex < parentForm->joints)
                                       ? parentForm->shownJoints
                                       : parent->pMotionGlobalMat;

        x2_xglMatrixStackLoad(actor->localMatrix.m);
        x2_xglMatrixStackMul(parentJoints[actor->slotIndex].m);
        x2_xglMatrixStackMul(((XenoMatrix *)((unsigned char *)pack + pack->jointMatrixOffset))[actor->slotIndex - 2].m);
        x2_xglMatrixStackSave(actor->localMatrix.m);
    }
}

/* The form whose draw is under way, and whether the draw is the logic frame's. The draw makes the
 * actor's matrix first (x2_XenoActorPushMatrix); xenoStepAfterPush then keeps it (the logic
 * frame's draw) and puts the form at r in. */
static XenoStepForm *xenoStepDrawing;
static XenoStepForm *xenoStepLastTickForm;
static int xenoStepDrawingTick;
static XenoActor *xenoStepShownActor;
static float xenoStepShownAnimTime;

static void xenoStepShow(XenoActor *actor, XenoStepForm *form, float r);

static void xenoStepMarkAborted(void) {
    if (xenoStepLastTickForm != 0) {
        xenoStepLastTickForm->skipped = 1;
        xenoStepLastTickForm = 0;
    }
}

static void xenoStepAfterPush(XenoActor *actor) {
    XenoStepForm *form = xenoStepDrawing;

    xenoStepLastTickForm = 0;
    if (form == 0) {
        return;
    }
    xenoStepDrawing = 0;
    if (xenoStepDrawingTick) {
        xenoStepLastTickForm = form;
        form->skipped = 0;
        form->local = actor->localMatrix;
        if (form->before >= 0) {
            if (xenoPoseWasCut(actor, xenoTickDrawLogic)) {
                form->before = -1;
            } else if (actor->parent != 0) {
                const int formIndex = (int)(form - xenoStepForms[xenoStepBank]);
                const XenoActor *p;

                for (p = actor->parent; p != 0; p = p->parent) {
                    const XenoStepForm *parentForm = xenoStepFindCurrentForm(p, formIndex);

                    if (xenoPoseWasCut(p, xenoTickDrawLogic) ||
                        (parentForm != 0 && (parentForm->before < 0 || parentForm->skipped))) {
                        form->before = -1;
                        break;
                    }
                }
            }
            if (form->before >= 0) {
                const XenoStepForm *old = &xenoStepForms[xenoStepBank ^ 1][form->before];
                const float last = old->before >= 0 ? old->move : 0.0f;
                const float localMove = xenoStepDistance(form->local.m[3], old->local.m[3]);
                const float formRoot[4] = {form->root.x, form->root.y, form->root.z, form->root.w};
                const float oldRoot[4] = {old->root.x, old->root.y, old->root.z, old->root.w};
                const float rootMove = xenoStepDistance(formRoot, oldRoot);

                form->move = localMove > rootMove ? localMove : rootMove;
                if (!(form->move <= 2.0f * last + XENO_STEP_PLACE)) {
                    form->before = -1;
                }
            }
        }
    }
    xenoStepShow(actor, form, x2_StepShown);
}

/* PORT: places and turns that the pictures show for actors that take their own step on the pieces
 * (x2_XenoActorStepPlace), until the actors of the picture are drawn. */
#define XENO_STEP_PLACES 4
static XenoActor *xenoStepPlaceActors[XENO_STEP_PLACES];
static Vector4 xenoStepPlacePositions[XENO_STEP_PLACES], xenoStepPlaceRotations[XENO_STEP_PLACES];
static int xenoStepPlaceCount;

/* Invalidates kept draw-step entries for a released actor so a reused pool slot never pairs with it. */
static void xenoStepForget(const XenoActor *actor) {
    int bank, i;

    for (bank = 0; bank < 2; bank++) {
        for (i = 0; i < xenoStepCount[bank]; i++) {
            if (xenoStepActors[bank][i] == actor) {
                xenoStepActors[bank][i] = 0;
            }
        }
    }
}

/* Clears all kept sub-frame pose and draw-step state when the actor pool is re-initialized. */
static void xenoStepPoolReset(void) {
    xenoStepCount[0] = 0;
    xenoStepCount[1] = 0;
    xenoTickDrawCount = 0;
    xenoTickDrawCursor = 0;
    xenoTickDrawLogic = ~(uint64_t)0;
    xenoPoseRecordCount = 0;
    xenoPoseArenaUsed = 0;
    xenoPoseArenaLogic = ~(uint64_t)0;
    xenoStepPlaceCount = 0;
    xenoStepShownCount = 0;
    xenoStepShownActor = 0;
    xenoStepShownAnimTime = 0.0f;
    xenoStepDrawing = 0;
    xenoStepDrawingTick = 0;
}

void x2_XenoActorStepPlace(XenoActor *actor, const Vector4 *position, const Vector4 *rotation) {
    if (actor == 0 || xenoStepPlaceCount >= XENO_STEP_PLACES) {
        return;
    }
    xenoStepPlaceActors[xenoStepPlaceCount] = actor;
    xenoStepPlacePositions[xenoStepPlaceCount] = *position;
    xenoStepPlaceRotations[xenoStepPlaceCount] = *rotation;
    xenoStepPlaceCount++;
}

/* The actor's matrix made by the draw from the place and turn that the picture shows for it, when
 * it takes its own step. Returns 0 when it does not. */
static int xenoStepPlaced(XenoActor *actor, Vector4 *outPosition, Vector4 *outRotation) {
    int i;

    /* Attached children take their base transform from actor->parent, not actor->position/rotation. */
    if (actor->parent != 0) {
        return 0;
    }
    for (i = 0; i < xenoStepPlaceCount; i++) {
        if (xenoStepPlaceActors[i] == actor) {
            const Vector4 position = actor->position, rotation = actor->rotation;

            actor->position = xenoStepPlacePositions[i];
            actor->rotation = xenoStepPlaceRotations[i];
            x2_XenoActorPushMatrix(actor);
            actor->position = position;
            actor->rotation = rotation;
            if (outPosition != 0) {
                *outPosition = xenoStepPlacePositions[i];
            }
            if (outRotation != 0) {
                *outRotation = xenoStepPlaceRotations[i];
            }
            return 1;
        }
    }
    return 0;
}

/* Gives the actor back what it held before its form at r was put in. */
static void xenoStepPutBack(XenoActor *actor, XenoStepForm *form) {
    if (form == 0 || !form->shown) {
        return;
    }
    form->shown = 0;
    actor->localMatrix = form->local;
    actor->vector80 = form->root;
    actor->pMotionGlobalMat = form->logicJoints;
    actor->pPartsMat = form->logicParts;
    if (xenoStepShownActor == actor) {
        xenoStepShownActor = 0;
    }
}

/* A rotation and scale part of a matrix (its first three rows) as a unit quaternion and the
 * lengths of the rows. Returns -1 for a row of no length (degenerate/zero-scale), 0 for a
 * mirrored matrix, and 1 for a proper rotation with positive scale. */
static int xenoStepSplit(const float m[4][4], float q[4], float scale[3]) {
    float r[3][3];
    float trace, s, det;
    int i, j;

    for (i = 0; i < 3; i++) {
        scale[i] = sqrtf(m[i][0] * m[i][0] + m[i][1] * m[i][1] + m[i][2] * m[i][2]);
        if (!(scale[i] > 1.0e-6f)) {
            return -1;
        }
        for (j = 0; j < 3; j++) {
            r[i][j] = m[i][j] / scale[i];
        }
    }
    det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
          r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (!(det > 0.0f)) {
        return 0;
    }
    trace = r[0][0] + r[1][1] + r[2][2];
    if (trace > 0.0f) {
        s = sqrtf(trace + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (r[1][2] - r[2][1]) / s;
        q[1] = (r[2][0] - r[0][2]) / s;
        q[2] = (r[0][1] - r[1][0]) / s;
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        s = sqrtf(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2.0f;
        q[3] = (r[1][2] - r[2][1]) / s;
        q[0] = 0.25f * s;
        q[1] = (r[1][0] + r[0][1]) / s;
        q[2] = (r[2][0] + r[0][2]) / s;
    } else if (r[1][1] > r[2][2]) {
        s = sqrtf(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2.0f;
        q[3] = (r[2][0] - r[0][2]) / s;
        q[0] = (r[1][0] + r[0][1]) / s;
        q[1] = 0.25f * s;
        q[2] = (r[2][1] + r[1][2]) / s;
    } else {
        s = sqrtf(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2.0f;
        q[3] = (r[0][1] - r[1][0]) / s;
        q[0] = (r[2][0] + r[0][2]) / s;
        q[1] = (r[2][1] + r[1][2]) / s;
        q[2] = 0.25f * s;
    }
    return 1;
}

/* The matrix on its way from a to b at r: see the comment above. */
#define XENO_STEP_TURN_AT_ONCE 0.70710678f
static void xenoStepMatrixAt(float out[4][4], const float a[4][4], const float b[4][4], float r) {
    float qa[4], qb[4], q[4], sa[3], sb[3];
    float dot, len, wa, wb, theta, sinTheta;
    float xx, yy, zz, xy, xz, yz, wx, wy, wz;
    int i, j, splitA, splitB;

    if (r >= 1.0f) {
        memcpy(out, b, sizeof(float) * 16);
        return;
    }
    splitA = xenoStepSplit(a, qa, sa);
    splitB = xenoStepSplit(b, qb, sb);
    /* Degenerate/zero-scale matrix (e.g., 0 -> 1 or 1 -> 0 pop-in/out across a cut): snap to b
     * instead of linearly lerping through fractional scales. */
    if (splitA < 0 || splitB < 0) {
        memcpy(out, b, sizeof(float) * 16);
        return;
    }
    for (i = 0; i < 4; i++) {
        out[i][3] = a[i][3] + (b[i][3] - a[i][3]) * r;
    }
    for (j = 0; j < 3; j++) {
        out[3][j] = a[3][j] + (b[3][j] - a[3][j]) * r;
    }
    if (splitA == 0 || splitB == 0) {
        for (i = 0; i < 3; i++) {
            for (j = 0; j < 3; j++) {
                out[i][j] = a[i][j] + (b[i][j] - a[i][j]) * r;
            }
        }
        return;
    }
    dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
    if (dot < 0.0f) {
        dot = -dot;
        for (i = 0; i < 4; i++) {
            qb[i] = -qb[i];
        }
    }
    /* A turn of more than a quarter in one logic frame is the actor facing another way at once (a
     * character on foot that turns to the stick), not a turn: the pictures show the new facing, as
     * the original did, instead of a spin through the faces between (the half of the angle is
     * the quaternions' own: cos 45 degrees for a quarter turn). */
    if (dot < XENO_STEP_TURN_AT_ONCE) {
        for (i = 0; i < 3; i++) {
            for (j = 0; j < 3; j++) {
                out[i][j] = b[i][j];
            }
        }
        return;
    }
    if (dot > 0.9995f) {
        wa = 1.0f - r;
        wb = r;
    } else {
        theta = acosf(dot);
        sinTheta = sinf(theta);
        wa = sinf((1.0f - r) * theta) / sinTheta;
        wb = sinf(r * theta) / sinTheta;
    }
    for (i = 0; i < 4; i++) {
        q[i] = qa[i] * wa + qb[i] * wb;
    }
    len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (i = 0; i < 4; i++) {
        q[i] /= len;
    }
    xx = q[0] * q[0];
    yy = q[1] * q[1];
    zz = q[2] * q[2];
    xy = q[0] * q[1];
    xz = q[0] * q[2];
    yz = q[1] * q[2];
    wx = q[3] * q[0];
    wy = q[3] * q[1];
    wz = q[3] * q[2];
    {
        const float rows[3][3] = {{1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz), 2.0f * (xz - wy)},
                                  {2.0f * (xy - wz), 1.0f - 2.0f * (xx + zz), 2.0f * (yz + wx)},
                                  {2.0f * (xz + wy), 2.0f * (yz - wx), 1.0f - 2.0f * (xx + yy)}};

        for (i = 0; i < 3; i++) {
            const float scale = sa[i] + (sb[i] - sa[i]) * r;

            for (j = 0; j < 3; j++) {
                out[i][j] = rows[i][j] * scale;
            }
        }
    }
}

void x2_XenoActorStepMatrixAt(float out[4][4], const float from[4][4], const float to[4][4], float r) {
    xenoStepMatrixAt(out, from, to, r);
}

/* Room for count matrices of a form that the draws of the frame show, or null. */
static XenoMatrix *xenoStepShownMatrices(int count) {
    XenoMatrix *shown;

    if (count <= 0 || xenoStepShownCount + count > XENO_STEP_MATRICES) {
        return 0;
    }
    shown = &xenoStepShown[xenoStepShownPool][xenoStepShownCount];
    xenoStepShownCount += count;
    return shown;
}

/* Puts in the actor's form at r (the actor holds the logic frame's form, whose matrix its draw has
 * just made). */
static void xenoStepShow(XenoActor *actor, XenoStepForm *form, float r) {
    const XenoStepForm *old = 0;
    const XenoStepForm *parentForm = 0;
    const int other = xenoStepBank ^ 1;
    const int formIndex = (int)(form - xenoStepForms[xenoStepBank]);
    const XenoPoseRecord *record;
    XenoMatrix *shownJoints = 0;
    int paired, canAttach;

    if (r >= 1.0f) {
        return;
    }
    paired = form->before >= 0 && form->before < xenoStepCount[other];
    if (actor->parent != 0) {
        parentForm = xenoStepFindCurrentForm(actor->parent, formIndex);
    }
    canAttach = xenoStepCanAttachFromParent(actor, parentForm);
    if (!paired && !canAttach) {
        return;
    }
    if (paired) {
        old = &xenoStepForms[other][form->before];
    }
    form->logicJoints = actor->pMotionGlobalMat;
    form->logicParts = actor->pPartsMat;
    form->shown = 1;
    xenoStepShownActor = actor;
    xenoStepShownAnimTime = actor->renderValue;
    if (paired) {
        if (!x2_XenoActorHoldFlag && (actor->drawFlags & XENO_DRAW_NO_TREE_UPDATE) == 0) {
            const float delta = form->renderValue - old->renderValue;
            const float tol = fabsf(actor->renderValue) * 1.0e-5f + 1.0e-4f;

            if (delta != 0.0f && fabsf(delta - actor->renderValue2) <= tol) {
                xenoStepShownAnimTime = old->renderValue + delta * r;
            }
        }
        record = xenoPoseKept(actor, xenoTickDrawLogic);
        if (record != 0) {
            XenoMatrix *joints = 0, *parts = 0;

            if (form->joints > 0 && record->matrices == form->joints) {
                joints = xenoStepShownMatrices(form->joints);
            }
            if (form->parts > 0 && record->parts == form->parts) {
                parts = xenoStepShownMatrices(form->parts);
            }
            xenoPoseSolve(record, r, joints, parts, form->logicJoints);
            if (joints != 0) {
                shownJoints = joints;
                actor->pMotionGlobalMat = joints;
                if (form->joints > 1) {
                    actor->vector80.x = joints[1].m[3][0];
                    actor->vector80.y = joints[1].m[3][1];
                    actor->vector80.z = joints[1].m[3][2];
                }
            }
            if (parts != 0) {
                actor->pPartsMat = parts;
            }
        }
    }
    if (canAttach) {
        xenoStepAttachFromParent(actor, parentForm);
        form->shownPosition = parentForm->shownPosition;
        form->shownRotationY = parentForm->shownRotationY;
    } else {
        Vector4 placedPos, placedRot;

        if (xenoStepPlaced(actor, &placedPos, &placedRot)) {
            form->shownPosition = placedPos;
            form->shownRotationY = placedRot.y;
        } else {
            float turn = form->rotationY - old->rotationY;

            xenoStepMatrixAt(actor->localMatrix.m, old->local.m, form->local.m, r);
            form->shownPosition.x = old->position.x + (form->position.x - old->position.x) * r;
            form->shownPosition.y = old->position.y + (form->position.y - old->position.y) * r;
            form->shownPosition.z = old->position.z + (form->position.z - old->position.z) * r;
            form->shownPosition.w = form->position.w;
            while (turn > 3.1415927f) {
                turn -= 6.2831855f;
            }
            while (turn < -3.1415927f) {
                turn += 6.2831855f;
            }
            form->shownRotationY = fabsf(turn) <= 1.5707964f ? old->rotationY + turn * r : form->rotationY;
        }
    }
    form->shownLocal = actor->localMatrix;
    form->shownRoot = actor->vector80;
    form->shownJoints = shownJoints;
    form->shadowValid = 1;
}

void x2_XenoActorStepAudit(unsigned long long logic, float reached) {
    const int other = xenoStepBank ^ 1;
    int i;

    if (logic != xenoTickDrawLogic + 1) {
        return;
    }
    for (i = 0; i < xenoStepCount[xenoStepBank]; i++) {
        const XenoStepForm *form = &xenoStepForms[xenoStepBank][i];
        const XenoStepForm *old;
        float shown[4][4];
        float turn = 0.0f;
        int row, column;

        if (form->before < 0 || form->before >= xenoStepCount[other]) {
            continue;
        }
        old = &xenoStepForms[other][form->before];
        xenoStepMatrixAt(shown, old->local.m, form->local.m, reached >= 1.0f ? 1.0f : reached);
        for (row = 0; row < 3; row++) {
            for (column = 0; column < 3; column++) {
                const float apart = fabsf(shown[row][column] - form->local.m[row][column]);

                if (apart > turn) {
                    turn = apart;
                }
            }
        }
        xenoStepChecks++;
        x2_step_pose_count(X2_STEP_POSE_ACTOR, xenoStepChecks);
        {
            const float place = xenoStepDistance(shown[3], form->local.m[3]);

            if (fabsf(reached - 1.0f) > 1.0e-4f || place > 1.0e-3f || turn > 1.0e-4f) {
                x2_step_pose_mismatch(X2_STEP_POSE_ACTOR, i, xenoTickDrawLogic, reached, place, turn);
            }
        }
    }
    /* The pose that the animation library produces again at the part reached is the logic frame's
     * pose, to the bit: the joints (with the hair and coats) and the animated parts. */
    for (i = 0; i < xenoPoseRecordCount; i++) {
        const XenoPoseRecord *record = &xenoPoseRecords[i];
        const XenoActor *actor = record->actor;
        float place = 0.0f, turn = 0.0f;
        int m, row, column;

        if (record->logic != xenoTickDrawLogic) {
            continue;
        }
        if (record->matrices > 0 && (actor->pHrcData == 0 || actor->pMotionGlobalMat == 0 ||
                                     (int)actor->pHrcData->numTransform != record->matrices)) {
            continue;
        }
        if (record->parts > 0 && actor->pPartsMat == 0) {
            continue;
        }
        xenoPoseSolve(record, fabsf(reached - 1.0f) <= 1.0e-4f ? 1.0f : reached, xenoPoseAuditJoints, xenoPoseAuditParts,
                      actor->pMotionGlobalMat);
        for (m = 0; m < record->matrices + record->parts; m++) {
            const XenoMatrix *shown = m < record->matrices ? &xenoPoseAuditJoints[m] : &xenoPoseAuditParts[m - record->matrices];
            const XenoMatrix *logical = m < record->matrices ? &actor->pMotionGlobalMat[m]
                                                             : &((const XenoMatrix *)actor->pPartsMat)[m - record->matrices];

            for (row = 0; row < 3; row++) {
                for (column = 0; column < 3; column++) {
                    const float apart = fabsf(shown->m[row][column] - logical->m[row][column]);

                    if (apart > turn) {
                        turn = apart;
                    }
                }
            }
            {
                const float apart = xenoStepDistance(shown->m[3], logical->m[3]);

                if (apart > place) {
                    place = apart;
                }
            }
        }
        xenoStepChecks++;
        x2_step_pose_count(X2_STEP_POSE_ACTOR, xenoStepChecks);
        if (place != 0.0f || turn != 0.0f) {
            x2_step_pose_mismatch(X2_STEP_POSE_ACTOR, i, xenoTickDrawLogic, reached, place, turn);
        }
    }
}

void x2_XenoActorDrawAgainBegin(void) {
    xenoTickDrawCursor = 0;
    xenoStepShownPool ^= 1;
    xenoStepShownCount = 0;
}

static void xenoActorDrawMotionBody(XenoActor *actor);

void x2_XenoActorDrawMotion(XenoActor *actor) {
    XenoActorDrawSaved now;
    int i;

    if (!x2_StepDrawRun) {
        XenoStepForm *form = 0;

        if (zstep_active() && actor != 0 && xenoTickDrawCount < XENO_TICK_DRAW_COPIES) {
            xenoTickDrawActors[xenoTickDrawCount] = actor;
            xenoStepKeep(actor, xenoTickDrawCount);
            form = &xenoStepForms[xenoStepBank][xenoTickDrawCount];
            form->local = actor->localMatrix;
            xenoActorSaveDrawFields(&xenoTickDrawCopies[xenoTickDrawCount++], actor, 0);
        }
        xenoStepDrawing = form;
        xenoStepDrawingTick = 1;
        xenoActorDrawMotionBody(actor);
        xenoStepDrawing = 0;
        xenoStepPutBack(actor, form);
        return;
    }
    for (i = xenoTickDrawCursor; i < xenoTickDrawCount && xenoTickDrawActors[i] != actor; i++) {
    }
    if (i >= xenoTickDrawCount) {
        /* The logic frame did not draw the actor, or kept no copy of it: it is drawn as it is. */
        if (xenoTickDrawCount < XENO_TICK_DRAW_COPIES) {
            return;
        }
        xenoActorSaveDrawFields(&now, actor, 0);
        xenoActorDrawMotionBody(actor);
        xenoActorRestoreDrawFields(actor, &now);
        return;
    }
    xenoTickDrawCursor = i + 1;
    xenoActorSaveDrawFields(&now, actor, xenoTickDrawCopies[i].hasSourceLight);
    xenoActorRestoreDrawFields(actor, &xenoTickDrawCopies[i]);
    xenoStepDrawing = i < xenoStepCount[xenoStepBank] ? &xenoStepForms[xenoStepBank][i] : 0;
    xenoStepDrawingTick = 0;
    xenoActorDrawMotionBody(actor);
    xenoStepDrawing = 0;
    if (i < xenoStepCount[xenoStepBank]) {
        xenoStepForms[xenoStepBank][i].shown = 0;
    }
    xenoStepShownActor = 0;
    xenoActorRestoreDrawFields(actor, &now);
}

static void xenoActorDrawMotionBody(XenoActor *actor) {
    PxyHeader *pack;
    XenoMatrix *localMatrix;
    void *visibility;
    PxyHeader *jointPack;
    Matrix *joints;
    XenoMatrix *jointBase;
    PxyHeader *subPack;
    PxyRange *range;
    PxyGeometry *geometry;
    XenoLight *light;
    XenoHrc *hrc;
    XenoMatrix *focus;
    DoublewordAlignedVector4 position;
    int renderFlags;
    u32 flags;
    float scale;
    float animTime;
    int joint;
    int part;
    int child;

    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x5BB);
    }
    /* original keeps this redundant actor != 0 test below; removing it moves code */
    actor->drawFlags &= ~XENO_DRAW_MODEL_HIDDEN;
    if (actor->drawFlags & (XENO_DRAW_SKIP_ONCE | XENO_DRAW_HIDDEN)) {
        actor->drawFlags &= ~XENO_DRAW_SKIP_ONCE;
        return;
    }
    x2_XenoActorPushMatrix(actor);
    xenoStepAfterPush(actor);
    if (actor->pMotionGlobalMat != 0 && (actor->attr & 2)) {
        if (actor->pHrcData == 0) {
            x2_assertFailed(x2_xenoActorAssertExprMotionPackHrcData, x2_xenoActorAssertFile, 0x5CE);
        }
        if (actor->pMotionGlobalMat == 0) {
            x2_assertFailed(x2_xenoActorAssertExprMotionPackGlobalMat, x2_xenoActorAssertFile, 0x5CF);
        }
        /* The actor is the joint state, and XenoMatrix is the matrix view the actor stores its global and local
         * matrices as. */
        x2_tiDrawJointDrawLists(actor, (float (*)[4][4])actor->pMotionGlobalMat,
                             (float (*)[4][4]) & actor->localMatrix);
        if (actor->attr & 4) {
            x2_XenoActorRefreshItems(actor);
        }
    }
    if (actor != 0 && (pack = XenoActorPack(actor)) != 0 && pack->magic[0] == 'p' && pack->magic[1] == 'x' &&
        pack->magic[2] == 'y') {
        localMatrix = &actor->localMatrix;
        if (actor->state != 0) {
            x2_pxyLatchActorState(actor->state);
            actor->state = 0;
        }
        x2_nmlModelSetDrawMatrix(localMatrix->m);
        x2_nmlModelSetScale(&actor->scale);
        if (actor->colorIndex[0] != XENO_COLOR_INDEX_NONE) {
            x2_pxySetColorIndexSource(actor->colorIndex);
        }
        if (actor->parent != 0) {
            x2_nmlModelSetParent(XenoActorPack(actor->parent));
            if ((actor->parent->drawFlags & XENO_DRAW_CAMERA_FADE) && actor->parent->alphaScale < 1.0f) {
                x2_nmlModelSetStencil(1);
                x2_nmlModelSetZwrite(1);
                x2_nmlModelSetTransparency(actor->parent->alpha * actor->parent->alphaScale);
                if (actor->parent->alpha * actor->parent->alphaScale <= 0.0f) {
                    xenoStepMarkAborted();
                    x2_pxyAbortModel();
                    return;
                }
            }
        } else {
            if (actor->drawFlags & XENO_DRAW_LIGHT) {
                light = &actor->light;
                if (actor->drawFlags & XENO_DRAW_LIGHT_SOURCE) {
                    light = &actor->sourceLight;
                    x2_xglLightPackBuildByName((XglLightSet *)light, (const char *)actor->lightSource,
                                            &actor->sourceBlock);
                }
                x2_pxySetLightPtr((XglLightSet *)light);
                if (light->intensity > 0.0f) {
                    actor->drawFlags |= XENO_DRAW_LIGHT_ACTIVE;
                } else {
                    actor->drawFlags &= ~XENO_DRAW_LIGHT_ACTIVE;
                }
                if (actor->drawFlags & XENO_DRAW_LIGHT_ACTIVE) {
                    x2_nmlModelSetHumanModel();
                }
            }
            if (actor->drawFlags & XENO_DRAW_AFTER_LIGHT) {
                x2_nmlModelSetDropPass();
            }
            if ((actor->drawFlags & XENO_DRAW_CAMERA_FADE) && actor->alphaScale < 1.0f) {
                x2_nmlModelSetStencil(1);
                x2_nmlModelSetZwrite(1);
                x2_nmlModelSetTransparency(actor->alpha * actor->alphaScale);
                if (actor->alpha * actor->alphaScale <= 0.0f) {
                    xenoStepMarkAborted();
                    x2_pxyAbortModel();
                    return;
                }
            }
        }
        if (actor->drawFlags & XENO_DRAW_COLOR) {
            x2_nmlModelSetFogCol(&actor->fogColor);
            x2_nmlModelSetFogDist(actor->fogDist.x, actor->fogDist.y, actor->fogDist.z, actor->fogDist.w);
        }
        if (actor->drawFlags & XENO_DRAW_ALPHA) {
            range = (PxyRange *)((char *)pack + pack->rangeOffset);
            x2_nmlModelSetStencil(1);
            if (range->count != 0) {
                x2_nmlModelSetZwrite(1);
            }
            x2_nmlModelSetTransparency(actor->alpha);
            if (actor->alpha <= 0.0f) {
                xenoStepMarkAborted();
                x2_pxyAbortModel();
                return;
            }
        }
        if (actor->drawFlags & XENO_DRAW_PRE_VISIBILITY) {
            x2_nmlModelSetShadowMapEntry();
        }
        visibility = actor->visibility;
        if (actor->drawFlags & XENO_DRAW_SOURCE) {
            x2_pxySetSourceDrawPass();
        }
        x2_pxySetHideMask(visibility);
        x2_nmlModelSetSortOffset(actor->modeValue3);
        position = actor->vector80;
        position.y += actor->heightOffset;
        x2_pxySetModelPosition(&position);
        if (actor->flags & XENO_FLAG_CHANNEL_BIT20) {
            x2_nmlModelSetTexMapCircle();
        }
        if (actor->drawFlags & XENO_DRAW_AFTER_POSITION) {
            x2_pxyRequestForcedVisibility();
        }
        {
            /* PORT: in dynamic shadow mode, field light areas that zero type4Value (drawParam)
             * to hide PS2's flat planar shadow on stairs/ramps/slopes (e.g. E2_MIL01/02,
             * E2_MOM22..28, E2_KUK01, E2_SUI*, E2_KML*) should still cast 3D shadow maps for
             * visible opaque field actors. */
            float shadowAlpha = actor->drawParam;
            if (x2_frame_dynamic_shadows() && shadowAlpha <= 0.0f && !(actor->drawFlags & 4) &&
                !(actor->drawFlags & 0x8000000) &&
                ((actor->drawFlags & XENO_DRAW_ALPHA) == 0 || actor->alpha >= 0.5f) && actor->moved >= 0 &&
                actor->moved < MAP_RECORD_COUNT && x2_uwamonoRecords[actor->moved].body.actor == actor &&
                (x2_uwamonoRecords[actor->moved].kind == MAP_KIND_ACTOR ||
                 x2_uwamonoRecords[actor->moved].kind == MAP_KIND_ACTOR_STATIC)) {
                shadowAlpha = 0.2f;
            }
            switch (actor->shadowType) {
            case 1:
                x2_pxySetShadowMode(1, shadowAlpha, actor->modeValue2, actor->modeValue4);
                if (actor->shadowHeightA != 0.0f || actor->shadowHeightB != 0.0f) {
                    x2_pxySetShadowHeightRange(actor->shadowHeightA, actor->shadowHeightB);
                } else {
                    scale = 1.0f;
                    if (pack->sphere.w >= 3.0f) {
                        scale = 5.0f;
                    }
                    x2_pxySetShadowHeightRange(actor->shadowHeightC * scale, actor->shadowHeightD * scale);
                }
                break;
            case 9: x2_pxySetShadowMode(5, shadowAlpha, actor->modeValue2, actor->modeValue4); break;
            case 8:
                x2_pxySetShadowMode(4, shadowAlpha, actor->modeValue2, actor->modeValue4);
                x2_pxySetShadowHeightRange(actor->shadowHeightA, actor->shadowHeightB);
                break;
            case 2: x2_pxySetShadowMode(2, shadowAlpha, actor->modeValue2, actor->modeValue4); break;
            case 3: x2_pxySetShadowMode(3, shadowAlpha, actor->modeValue2, actor->modeValue4); break;
            }
        }
        if (actor->pHrcData != 0 && (actor->motionKeys[0] != 0 || actor->motionKeys[1] != 0 ||
                                     actor->motionKeys[2] != 0 || actor->motionKeys[3] != 0)) {
            jointPack = XenoActorPack(actor);
            if (actor->pHrcData->numTransform - 2 < jointPack->nJointMatrix) {
                x2_assertFailed(x2_xenoActorAssertExprJointMatrixCount, x2_xenoActorAssertFile, 0x684);
            }
            if (jointPack->nJointMatrix != 0) {
                joints = x2_nmlPacketSetAttributeAlloc16N(jointPack->nJointMatrix * 4);
                jointBase = (XenoMatrix *)((char *)jointPack + jointPack->jointMatrixOffset);
                for (joint = 0; joint < jointPack->nJointMatrix; joint++) {
                    x2_xglMatrixMul(joints[joint].rows, actor->pMotionGlobalMat[joint + 2].m, jointBase[joint].m);
                }
                x2_pxySetJointMatrices(joints, (Matrix *)&actor->pMotionGlobalMat[2]);
                x2_pxySetMotionGlobalMatrices((Matrix *)&actor->pMotionGlobalMat[2]);
            }
            if (actor->attr & 4) {
                x2_XenoActorRefreshItems(actor);
            }
            x2_tiMotionUpdateVisibility(XenoActorMotionPack(actor), visibility);
            flags = actor->drawFlags;
            if (!(flags & XENO_DRAW_FOCUS_LOCKED)) {
                hrc = actor->pHrcData;
                if (hrc->skipCount != 0 && (hrc->flags & 4)) {
                    focus = &actor->matrices[hrc->jointCount + hrc->joint2Count + hrc->joint3Count];
                    actor->drawFlags = flags | XENO_DRAW_FOCUS_PENDING;
                    actor->focusX = focus->m[3][2];
                    actor->focusY = focus->m[3][1];
                } else {
                    actor->focusX = 0.0f;
                    actor->focusY = 0.0f;
                }
            }
        } else if (actor->rsrc[XAct_Rsrc_PAM] != 0) {
            if (actor->pPamData == 0) {
                x2_assertFailed(x2_xenoActorAssertExprMotionPackPamData, x2_xenoActorAssertFile, 0x6AE);
            }
            x2_pxySetPartMatrices(actor->pPartsMat);
        }
        if (actor->rsrc[XAct_Rsrc_TEX] != 0) {
            x2_nmlModelSetTexture(XenoActorTexture(actor));
        }
        if ((actor->drawFlags & XENO_DRAW_POST_MASK) || actor->clipPlaneCount != 0) {
            if (actor->drawFlags & XENO_DRAW_POST_FIRST) {
                x2_pxySetShadowFirstPass();
            }
            if (actor->drawFlags & (XENO_DRAW_FOCUS_PENDING | XENO_DRAW_FOCUS_LOCKED)) {
                x2_pxySetFocus(actor->focusX, actor->focusY);
                actor->drawFlags &= ~XENO_DRAW_FOCUS_PENDING;
                actor->drawFlags &= ~XENO_DRAW_FOCUS_LOCKED;
            }
            if (actor->drawFlags & XENO_DRAW_OFFSET_B) {
                x2_pxySetFocus(actor->modeValue2, actor->modeValue3);
            }
            if (actor->drawFlags & XENO_DRAW_SHADOW_PROJECT) {
                x2_nmlModelSetStencil(1);
                x2_nmlModelSetZwrite(1);
                x2_nmlModelSetTransparency(actor->alpha);
                x2_pxySetClipPlaneWithAngle((Vector4Elements *)&actor->clipPlaneA, (Vector4Elements *)&actor->clipPlaneB,
                                         (PxyAngle *)actor->clipPlaneC);
            } else if (actor->drawFlags & XENO_DRAW_SHADOW_STENCIL) {
                x2_pxyAddClipPlanePair((PxyRowBits *)&actor->clipPlaneA, (PxyRowBits *)&actor->clipPlaneB);
                x2_pxyAddClipPlanePair((PxyRowBits *)actor->clipPlaneA2, (PxyRowBits *)actor->clipPlaneB2);
                actor->drawFlags &= ~XENO_DRAW_SHADOW_STENCIL;
            }
            if (actor->clipPlaneCount != 0) {
                if (pack->flags & 0x2000) {
                    geometry = (PxyGeometry *)((char *)pack + pack->geometryOffset);
                    memset(actor->geometryMask, 0, sizeof(actor->geometryMask));
                    for (part = 0; part < pack->geometryCount; part++) {
                        if (geometry->flags & 0x100000) {
                            actor->geometryMask[part >> 5] |= 1 << (part & 0x1F);
                        }
                        geometry++;
                    }
                }
                x2_pxySetClipPlaneMasked((PxyRowBits *)&actor->clipPlaneA, (PxyRowBits *)&actor->clipPlaneB,
                                      actor->clipPlaneCount, actor->clipPlaneValue, actor->clipPlaneValue2,
                                      actor->clipPlaneValue3, actor->geometryMask);
            }
            if (actor->drawFlags & XENO_DRAW_TRANSLUCENT) {
                x2_pxySetFogWhite();
            }
        }
        renderFlags = actor->renderFlags;
        if (actor->drawFlags & XENO_DRAW_RENDER_2) {
            renderFlags |= XENO_RENDER_FLAG_2;
        }
        subPack = XenoActorPack(actor);
        animTime = (zstep_active() && x2_StepShown < 1.0f && xenoStepShownActor == actor) ? xenoStepShownAnimTime
                                                                                          : actor->renderValue;
        x2_pxySetAnimTime(animTime);
        x2_nmlModelSetRenderLevel(renderFlags);
        x2_pxySubmitModel(subPack);
        if (x2_pxyIsModelHidden() != 0) {
            actor->drawFlags |= XENO_DRAW_MODEL_HIDDEN;
        }
        if (subPack->subPackOffset != 0) {
            x2_nmlModelSetParent(subPack);
            x2_nmlModelSetDrawMatrix(localMatrix->m);
            if (actor->drawFlags & XENO_DRAW_COLOR) {
                x2_nmlModelSetFogCol(&actor->fogColor);
                x2_nmlModelSetFogDist(actor->fogDist.x, actor->fogDist.y, actor->fogDist.z, actor->fogDist.w);
            }
            if (actor->drawFlags & XENO_DRAW_LIGHT) {
                x2_pxySetLightPtr((XglLightSet *)&actor->light);
            }
            if (actor->rsrc[XAct_Rsrc_TEX] != 0) {
                x2_nmlModelSetTexture(XenoActorTexture(actor));
            }
            x2_pxySetHideMask(actor->subVisibility);
            x2_pxySetSecondPartMask(actor->block520);
            x2_pxySetAnimTime(animTime);
            x2_nmlModelSetRenderLevel(renderFlags);
            x2_pxySubmitModel((PxyHeader *)((char *)subPack + subPack->subPackOffset));
        }
    }
    /* PORT: the children make their matrices from the joints of the logic frame and show their own
     * form at r. */
    if (xenoStepShownActor == actor) {
        int index;

        for (index = 0; index < xenoStepCount[xenoStepBank]; index++) {
            if (xenoStepForms[xenoStepBank][index].shown && xenoStepActors[xenoStepBank][index] == actor) {
                xenoStepPutBack(actor, &xenoStepForms[xenoStepBank][index]);
                break;
            }
        }
    }
    for (child = 0; child < 8; child++) {
        if (actor->children[child] != 0) {
            x2_XenoActorDrawMotion(actor->children[child]);
        }
    }
}

/* XenoActorReleaseAll: releases every record in the active table. */
void x2_XenoActorReleaseAll(void) {
    int index;
    XenoActor *activeRecord;

    index = 0;
    if (x2_XenoActorPoolCount > 0) {
        do {
            activeRecord = x2_XenoActorActiveTable[index];
            index += 1;
            if (activeRecord != 0) {
                x2_XenoActorRelease(activeRecord);
            }
        } while (index < x2_XenoActorPoolCount);
    }
}

void x2_XenoActorDoit(void) {
    int i;

    if (x2_XenoActorHoldFlag == 0) {
        for (i = 0; i < x2_XenoActorPoolCount;) {
            XenoActor *actor = x2_XenoActorActiveTable[i++];
            if (actor != 0 && actor->parent == 0 && (actor->drawFlags & XENO_DRAW_NO_TREE_UPDATE) == 0) {
                x2_XenoActorUpdateTree(actor);
            }
        }
    }
}

/* act_3.c takes the actor as its own ActShadowActor view of XenoActor (a layout view, see there), so this one stays
 * local. */
void x2_ACT_DrawShadow(XenoActor *actor);

/* PORT: applies the actor's interpolated pose from xenoStepShow for classic shadow drawing
 * (x2_ACT_DrawShadow) and restores the logic pose immediately after. */
static void xenoStepDrawShadow(XenoActor *actor) {
    if (x2_StepShown < 1.0f) {
        int j;

        for (j = 0; j < xenoStepCount[xenoStepBank]; j++) {
            if (xenoStepActors[xenoStepBank][j] == actor && xenoStepForms[xenoStepBank][j].shadowValid) {
                const XenoStepForm *form = &xenoStepForms[xenoStepBank][j];
                const Vector4 savedPos = actor->position;
                const float savedRotY = actor->rotation.y;
                const XenoMatrix savedLocal = actor->localMatrix;
                const Vector4 savedRoot = actor->vector80;
                XenoMatrix *const savedJoints = actor->pMotionGlobalMat;

                actor->position = form->shownPosition;
                actor->rotation.y = form->shownRotationY;
                actor->localMatrix = form->shownLocal;
                actor->vector80 = form->shownRoot;
                if (form->shownJoints != 0) {
                    actor->pMotionGlobalMat = form->shownJoints;
                }
                x2_ACT_DrawShadow(actor);
                actor->position = savedPos;
                actor->rotation.y = savedRotY;
                actor->localMatrix = savedLocal;
                actor->vector80 = savedRoot;
                actor->pMotionGlobalMat = savedJoints;
                return;
            }
        }
    }
    x2_ACT_DrawShadow(actor);
}

/* XenoActorDisp: draws every root actor of the active table, then the shadows when one of them uses draw mode 6 or 7.
 */
void x2_XenoActorDisp(void) {
    int i;
    int drawShadows = 0;
    XenoActor *actor;
    x2_pxyAbortModel();
    if (!x2_StepDrawRun && xenoTickDrawLogic != x2_xglStepLogicFrame()) {
        xenoStepLogicBegin(x2_xglStepLogicFrame(), xenoTickDrawLogic);
        xenoTickDrawLogic = x2_xglStepLogicFrame();
        xenoTickDrawCount = 0;
    }
    for (i = 0; i < xenoStepCount[xenoStepBank]; i++) {
        xenoStepForms[xenoStepBank][i].shadowValid = 0;
    }
    for (i = 0; i < x2_XenoActorPoolCount; i++) {
        actor = x2_XenoActorActiveTable[i];
        if (actor != 0 && actor->parent == 0) {
            x2_XenoActorDrawMotion(actor);
            actor = x2_XenoActorActiveTable[i];
            if (actor->shadowType == 6 || actor->shadowType == 7) {
                drawShadows = 1;
            }
        }
    }
    if (x2_frame_dynamic_shadows()) {
        for (i = 0; i < x2_XenoActorPoolCount; i++) {
            actor = x2_XenoActorActiveTable[i];
            if (actor != 0) {
                x2_ACT_DrawShadow(actor);
            }
        }
    } else if (drawShadows) {
        x2_ACT_DrawShadowBegin();
        for (i = 0; i < x2_XenoActorPoolCount; i++) {
            actor = x2_XenoActorActiveTable[i];
            if (actor != 0) {
                xenoStepDrawShadow(actor);
            }
        }
        x2_ACT_DrawShadowEnd();
    }
    /* PORT: the places of the picture are those of its draws only. */
    xenoStepPlaceCount = 0;
}

/* XenoActorFindPart: index of the part with the given name (strcmp search). */
int x2_XenoActorFindPart(XenoActor *actor, const char *name) {
    PxyHeader *pack;
    PxyGeometry *geom;
    int i;

    if (actor != 0 && name != 0 && (pack = XenoActorPack(actor)) != 0 && pack->magic[0] == 'p' &&
        pack->magic[1] == 'x' && pack->magic[2] == 'y') {
        geom = (PxyGeometry *)((unsigned char *)pack + pack->geometryOffset);
        for (i = 0; i < pack->geometryCount; i++) {
            if (strcmp((const char *)geom, name) == 0) {
                return i;
            }
            geom++;
        }
    }
    return -1;
}

/* XenoActorHidePart: hides a named part (sets its bit in the visibility word). */
int x2_XenoActorHidePart(XenoActor *actor, const char *partName) {
    PxyHeader *pack;
    PxyHeader *subPack;
    PxyGeometry *geom;
    PxyGeometry *subGeom;
    int i;

    if (actor != 0 && partName != 0 && (pack = XenoActorPack(actor)) != 0 && pack->magic[0] == 'p' &&
        pack->magic[1] == 'x' && pack->magic[2] == 'y') {
        geom = (PxyGeometry *)((unsigned char *)pack + pack->geometryOffset);
        if (pack->subPackOffset != 0) {
            subPack = (PxyHeader *)((unsigned char *)pack + pack->subPackOffset);
            subGeom = (PxyGeometry *)((unsigned char *)subPack + subPack->geometryOffset);
            for (i = 0; i < subPack->geometryCount; i++) {
                if (strcmp((const char *)subGeom, partName) == 0) {
                    actor->subVisibility[i >> 5] |= (1 << (i & 31));
                    return 1;
                }
                subGeom++;
            }
        }
        for (i = 0; i < pack->geometryCount; i++) {
            if (strcmp((const char *)geom, partName) == 0) {
                actor->visibility[i >> 5] |= (1 << (i & 31));
                return 1;
            }
            geom++;
        }
    }
    return 0;
}

/* XenoActorShowPart: shows a named part (clears its bit in the visibility word). */
int x2_XenoActorShowPart(XenoActor *actor, const char *partName) {
    PxyHeader *pack;
    PxyHeader *subPack;
    PxyGeometry *geom;
    PxyGeometry *subGeom;
    int i;

    if (actor != 0 && partName != 0 && (pack = XenoActorPack(actor)) != 0 && pack->magic[0] == 'p' &&
        pack->magic[1] == 'x' && pack->magic[2] == 'y') {
        geom = (PxyGeometry *)((unsigned char *)pack + pack->geometryOffset);
        if (pack->subPackOffset != 0) {
            subPack = (PxyHeader *)((unsigned char *)pack + pack->subPackOffset);
            subGeom = (PxyGeometry *)((unsigned char *)subPack + subPack->geometryOffset);
            for (i = 0; i < subPack->geometryCount; i++) {
                if (strcmp((const char *)subGeom, partName) == 0) {
                    actor->subVisibility[i >> 5] &= ~(1 << (i & 31));
                    return 1;
                }
                subGeom++;
            }
        }
        for (i = 0; i < pack->geometryCount; i++) {
            if (strcmp((const char *)geom, partName) == 0) {
                actor->visibility[i >> 5] &= ~(1 << (i & 31));
                return 1;
            }
            geom++;
        }
    }
    return 0;
}

void x2_XenoActorRequestJointShift(XenoActor *actor) {
    actor->flags |= XENO_FLAG_SHIFT_JOINTS;
}

/* XenoActorShiftJoints: adds or subtracts the actor offset to the translation of every joint. */
void x2_XenoActorShiftJoints(XenoActor *actor, int sign, int x, int y, int z) {
    XenoHrc *table = actor->pHrcData;
    u32 i;

    if (table != 0) {
        if (sign > 0) {
            for (i = 0; i < table->dynamicsCount; i++) {
                if (x) {
                    actor->jointRecords[i].translation.vector.x += actor->vector80.x;
                }
                if (y) {
                    actor->jointRecords[i].translation.vector.y += actor->vector80.y;
                }
                if (z) {
                    actor->jointRecords[i].translation.vector.z += actor->vector80.z;
                }
            }
        } else {
            for (i = 0; i < table->dynamicsCount; i++) {
                if (x) {
                    actor->jointRecords[i].translation.vector.x -= actor->vector80.x;
                }
                if (y) {
                    actor->jointRecords[i].translation.vector.y -= actor->vector80.y;
                }
                if (z) {
                    actor->jointRecords[i].translation.vector.z -= actor->vector80.z;
                }
            }
        }
    }
}

/* XenoActorWrapRotation: copies the position and rotation vectors and wraps the three rotation angles into [0, 2*pi).
 */
void x2_XenoActorWrapRotation(XenoActor *actor) {
    QuadwordCopy(&actor->previousPosition, &actor->position);
    QuadwordCopy(actor->angle, &actor->rotation);
    while (actor->angle[0] < 0.0f) {
        actor->angle[0] += 6.2831855f;
    }
    while (actor->angle[1] < 0.0f) {
        actor->angle[1] += 6.2831855f;
    }
    while (actor->angle[2] < 0.0f) {
        actor->angle[2] += 6.2831855f;
    }
    actor->flags |= XENO_FLAG_SKIP_DELTA;
}

/* XenoActorApplyRootOffset: moves the actor to its transformed position on the selected axes and shifts every joint
 * record back by the actor position on those axes. */
void x2_XenoActorApplyRootOffset(XenoActor *actor, int moveX, int moveY, int moveZ) {
    XenoHrc *table = actor->pHrcData;
    Vector4 point;
    u32 i;

    x2_XenoActorPushMatrix(actor);
    x2_xglCurMatrixSet(actor->localMatrix.m);
    x2_xglCurApplyVector(&point, &actor->vector80);
    if (moveX) {
        actor->position.x = point.x;
    }
    if (moveY) {
        actor->position.y = point.y;
    }
    if (moveZ) {
        actor->position.z = point.z;
    }
    for (i = 0; i < table->dynamicsCount; i++) {
        if (moveX) {
            actor->jointRecords[i].translation.vector.x -= actor->vector80.x;
        }
        if (moveY) {
            actor->jointRecords[i].translation.vector.y -= actor->vector80.y;
        }
        if (moveZ) {
            actor->jointRecords[i].translation.vector.z -= actor->vector80.z;
        }
    }
}

/* XenoActorSetFocusTarget: sets the actor's focus target point, shifts the previous point and draws the joint points
   when flag 0x100 is set. The two vector copies are the original's quadword-transfer inline asm (QuadwordCopy,
   include/quadword.h). */
void x2_XenoActorSetFocusTarget(XenoActor *actor, Vector4 *target) {
    f32 matrix[4][4];

    x2_tiWordSetBits(&actor->motion[0].flags, 0x10);
    QuadwordCopy(&actor->motion[0].vectors[0], target);
    QuadwordCopy(&actor->motion[0].vectors[1], &actor->motion[0].vectors[2]);
    if (actor->flags & XENO_FLAG_DRAW_POINTS) {
        x2_xglCurSetTranslate(&actor->motion[0].vectors[0]);
        x2_xglCurMatrixGet(matrix);
        x2_tiDrawJointDrawAxes(matrix, 1.5f);
    }
}

void x2_XenoActorSetInitCode(XenoActor *actor, int value) {
    actor->motionPack[1] = value;
}

/* XenoActorGetSlotRange: reads the two bounds of entry idx of the slot's range table as ints; 0 when the entry is
 * missing or its bounds are inverted. */
int x2_XenoActorGetSlotRange(XenoActor *actor, int slot, unsigned int idx, int *start, int *end) {
    OffsetTable *table;
    TiOffsetEntry *range;

    if (actor == 0) {
        x2_assertFailed(x2_xenoActorAssertExpr, x2_xenoActorAssertFile, 0x865);
    }
    table = XenoActorSlotTable(actor, slot);
    if (table == 0) {
        return 0;
    }
    if (idx < table->count) {
        range = (TiOffsetEntry *)((unsigned char *)table + *(table->entryOffsets + idx));
        if (!(range->rangeMin > range->rangeMax)) {
            *start = (int)range->rangeMin;
            *end = (int)range->rangeMax;
            return 1;
        }
    }
    return 0;
}

/* XenoActorGetPoolCount: returns the pool count XenoActorPoolCount. */
int x2_XenoActorGetPoolCount(void) {
    return x2_XenoActorPoolCount;
}

/* Applies the actor's position through its local matrix to id. id is declared int although the callee takes a Vector4
 * *: the original passes the raw word (the original bytes treat it as an int argument). */
void x2_XenoActorTransformOffset(struct XenoActor *actor, Vector4 *id) {
    x2_XenoActorPushMatrix(actor);
    x2_xglCurMatrixSet(actor->localMatrix.m);
    x2_xglCurApplyVector(id, &actor->vector80);
}

/* Quad index table of the drop-shadow contact circle; act_3.c (DrawDropShadowSub) reads it. Defined here. */
const u8 x2_dropShadowContactQuadIndices[56] = {4,  0,  1,  6,  1,  6,  7, 2, 7,  2,  3, 5,  12, 9,  8, 15, 8,  15, 14,
                                             11, 14, 11, 10, 13, 0,  4, 8, 12, 4,  1, 12, 9,  1,  7, 9,  15, 7,  3,
                                             15, 11, 3,  5,  11, 13, 5, 2, 13, 10, 2, 6,  10, 14, 6, 0,  14, 8};
