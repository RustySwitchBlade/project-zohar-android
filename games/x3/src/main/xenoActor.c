#include "common.h"
#include "shared.h"
#include "quadword.h"
#include "main/TiDynamicsColl.h"
#include "main/TiMRPackage.h"
#include "main/stageState.h"
#include "main/sv_get_image_item.h"
#include "main/undulate.h"
#include "main/xenoActor.h"
#include "main/xgl_2.h"
#include "main/nml_model_set.h"
#include "main/TiMotionSolver.h"
#include "main/xgl_thread.h"
#include "engine/zgs_console_float.h"
#include "x3_step_audit.h"
#include "x3_frame.h"
#include "x3_nml.h"
#include "vu0_macro.h"

#include <math.h>
#include <string.h>

extern Matrix4 x3_xglCurMatrix;
/* PORT: see the poses of the pictures between two logic frames below. */
static void xenoPoseForget(const XenoActor *actor);
static void xenoStepPoolReset(void);
/* Row-major 4x4 float matrix. */
struct TiDrawJointState;
extern void tiDrawJointDrawLists(struct TiDrawJointState *state, float (*pGlobalMat)[4][4], float (*current)[4][4]);
XglCamera *x3_xglStudioSelectGetActiveCamera(int index);
float x3_xglPointLength(Vector4 *a, Vector4 *b);
extern float x3_XenoActorFadeDistanceScale;
void x3_tiMRPackageInit(TiMRPackage *pMRPackage);
void x3_tiMRPackageSetAnimData(TiMRPackage *pMRPackage, TiOffsetEntry *entry);
void xglLightSetDefault(XglLightSet *lightSet);
struct RgHeap;
struct RgHeap *x3_InstanceOfRgHeapById(unsigned int heapId);
void x3_InitRgHeap(struct RgHeap *pHeap, void *pMemory, int size);
void x3_RgHeapFree(void *pPtr, const char *pSourceFile, int line);
void x3_assertFailed(const char *message, const char *file, int line);
void UnduParamInit(MapCollisionObject *object);
struct XenoActor;

void x3_XenoActorInit(struct XenoActor *actor);
void x3_XenoActorInitHeap(void *memory, int size);
int x3_XenoActorGetPoolCount(void);
void x3_XenoActorClearHoldFlag(void);
void x3_XenoActorRelease(XenoActor *actor);
void x3_XenoActorReleaseAll(void);
void x3_XenoActorSetHoldFlag(void);

/* The motion package of an actor (field shadowB, +0x560; motionPack in the original asserts) as the TiMRPackage of
 * main/TiMRPackage.h. Its state A (+0x570, stateFlags) and state B (+0x5C0) are the TiMRState blocks at +0x10 and +0x60
 * of the package. */
#define XenoActorPackageB(a) ((TiMRPackage *)&(a)->motionPack)
#define XenoActorStateA(a) (&XenoActorPackageB(a)->bodyAnimBlend)
#define XenoActorStateB(a) (&XenoActorPackageB(a)->faceAnimBlend)
/* Slot index halfword at +0x4C8: stored by the attach calls, read by XenoActorPushMatrix. */
#define XenoActorSlotIndex(a) ((a)->attachSlotIndex)
/* The model pack of an actor (rsrc slot XAct_Rsrc_MDL). */
#define XenoActorModelPack(a) ((PxyModelHeader *)(a)->rsrc[XAct_Rsrc_MDL])
/* The offset table of rsrc slot `slot` (slots 4 and up hold the motion tables). */
#define XenoActorSlotTable(a, slot) (((OffsetTable **)&(a)->rsrc[4])[slot])
/* The local matrix at +0xB0 as an XenoMatrix. */
#define XenoActorLocalMatrix(a) ((XenoMatrix *)&(a)->localMatrix)
/* The aim vector of state A at +0x590. */
#define XenoActorFocusVector(a) (&(a)->aimVector)
/* The "pxy" tag of a model pack (PxyModelHeader.magic), read as a little-endian 24-bit word. */
#define XENO_PXY_TAG 0x797870

extern int x3_XenoActorPoolCount;
extern XenoActor **x3_XenoActorActiveTable;
extern const char x3_gXenoActorExprPact[];
extern const char x3_gXenoActorSourceFile[];
extern unsigned char xenoActorAssertExpr[];
extern int x3_XenoActorHoldFlag;
extern int x3_xenoActorHrcItemLabel[];
extern unsigned char xenoActorAssertExpr[8];
void x3_XenoActorInit(XenoActor *actor);

/* Scaffold .rodata strings of this TU; the names the asserts pass to assertFailed and the strings of the asm functions.
 */
const char x3_gXenoActorSourceFile[16] = "xenoActor.euc.c";

const char x3_gXenoActorAssertDynamicsNotNil[24] = "pAct->pDynamics != NIL";

const char x3_gXenoActorAssertLocalMatNotNil[24] = "pAct->pLocalMat != NIL";

const char x3_gXenoActorAssertGlobalMatNotNil[24] = "pAct->pGlobalMat != NIL";

const char x3_gXenoActorAssertBlendMatNotNil[24] = "pAct->pBlendMat != NIL";

const char x3_gXenoActorAssertPartsInfoNull[40] = "pAct->motionPack.pPartsInfo==NULL";

const char x3_gXenoActorExprPact[8] = "pAct";

const char x3_gXenoClusterTagErrorFormat[40] = "*** Cluster is not \"CLST\" %c%c%c%c\n";

const char x3_gXenoActorExprBReleaseText[24] = "bRelease";

const char x3_gXenoActorAssertHrcData[32] = "pAct->motionPack.pHrcData";

const char x3_gXenoActorAssertMotionGlobalMat[32] = "pAct->motionPack.pGlobalMat";

const char x3_gXenoActorAssertJointMatrixCount[80] =
    "pAct->motionPack.pHrcData->numTransform - 1 >= pPxyHead->nJointMatrix";

void *x3_RgHeapAllocById(unsigned int heapId, unsigned int size, const char *pSourceFile, int line);

/* Allocates index 4x4 float matrices (0x40 bytes each) from RG heap 5, the actor matrix heap of XenoActorInitHeap. */
void *x3_XenoActorAllocMatrixBlock(int matrixSetIndex) {
    return x3_RgHeapAllocById(5, matrixSetIndex * sizeof(Matrix4), x3_gXenoActorSourceFile, 35);
}

/* Frees a matrix block from XenoActorAllocMatrixBlock when it is not null. */
void x3_XenoActorFreeMatrixBlock(void *matrixSetPtr) {
    if (matrixSetPtr != 0) {
        x3_RgHeapFree(matrixSetPtr, x3_gXenoActorSourceFile, 43);
    }
}

extern XenoActor *x3_XenoActorPool;

/* Returns the pool record at index, or null when the index is outside the live pool. */
XenoActor *x3_XenoActorPoolGet(int pooledActorIndex) {
    if (pooledActorIndex < 0 || pooledActorIndex >= x3_XenoActorPoolCount) {
        return 0;
    }
    return &x3_XenoActorPool[pooledActorIndex];
}

/* Header of resource slot 0: only the offset of its extra block is read here. */
typedef struct XenoRsrcHeader {
    unsigned char unk_00[0xD0];
    int subPackOffset;
} XenoRsrcHeader;

/* Data-driven byte offset: the offset is read from a resource header at run time. */
#define BYTE_OFFSET(base, off) ((unsigned char *)(base) + (off))

/* The built-in pool: 128 records and, behind them, the table of the active ones. The original reserved 0x6D0 bytes
 * per record and a 4-byte word per table entry in one static block. The port sizes both by the record and the
 * pointer of the host, so the records hold real pointers. */
#define XENO_ACTOR_DEFAULT_COUNT 128
static _Alignas(
    16) unsigned char xenoActorPoolBuffer[XENO_ACTOR_DEFAULT_COUNT * (sizeof(XenoActor) + sizeof(XenoActor *))];
/* The memory of the actor matrix heap (RG heap 5, XenoActorInitHeap): expanded from the original's
 * 0x40000 bytes to cover larger 64-bit RgHeapBlock headers and pointer-bearing structs. */
static _Alignas(16) unsigned char xenoActorHeapBuffer[0x80000];
void x3_tiGlobalCollClearCounters(void);
void x3_XenoActorSetFadeDistanceScale(float value);
void x3_tiMRStateSetValue(TiMRState *motionState, float channelValue);
struct TiXstRange;
void x3_tiMRPackageSetXstHeader(TiMRPackage *pMRPackage, struct TiXstRange *xstHeader);
/* The setters of the motion package (src/main/TiMRPackage.c) and the parts states (src/main/TiPartsAnim.c). */
void x3_tiMRPackageSetLocalMat(TiMRPackage *pMRPackage, Matrix4 *localMatrix);
void x3_tiMRPackageSetGlobalMat(TiMRPackage *pMRPackage, Matrix4 *globalMatrix);
void x3_tiMRPackageSetBlendMat(TiMRPackage *pMRPackage, Matrix4 *blendMatrix);
void x3_tiMRPackageSetPartsMat(TiMRPackage *pMRPackage, void *partsMatrix);
void x3_tiMRPackageSetHrcData(TiMRPackage *pMRPackage, TiHrcData *hrcData);
void x3_tiMRPackageSetAnimTable(TiMRPackage *pMRPackage, OffsetTable *animTable);
void x3_tiMRPackageSetFaceAnimData(TiMRPackage *pMRPackage, TiOffsetEntry *faceEntry);
void x3_tiMRPackageSetFaceAnimTable(TiMRPackage *pMRPackage, OffsetTable *faceTable);
void x3_tiMRPackageSetPartsAnimData(TiMRPackage *pMRPackage, TiPamData *pam);
void x3_tiMRPackageSetNodeTable(TiMRPackage *pMRPackage, TiNodeTable *nodePointTable);
void x3_tiMRPackageBindDynamics(TiMRPackage *pMRPackage, struct TiSolverState *solverBodies);
void x3_xrgPartsResetStates(TiMRPackage *pPack);
/* Builds the actor transform on the matrix stack from its parent (or from itself), saves it in localMatrix and
 * concatenates * the override matrix; a slot of 2 or more also multiplies by the parent's joint matrix and the pack's
 * joint matrix. */
void x3_XenoActorPushMatrix(XenoActor *actor);
void x3_xglCurMatrixSet(void *matrix);
void x3_xglCurApplyVector(Vector4 *in, Vector4 *out);
void x3_xglCurSetTranslate(Vector4 *point);
void x3_xglCurMatrixGet(void *matrix);
void x3_tiDrawJointDrawAxes(void *matrix, float scale);
void x3_xglLightSetDefaults(void *block);
void x3_tiWordClearBits(void *block, int mask);
void x3_tiWordSetBits(void *block, int mask);

/* Sets the pool base and count, places the active table after the pool, initializes every record and clears the heap,
 * the counters and the hold flag. */
unsigned char *x3_XenoActorPoolInit(void *actorPoolMemory, int actorPoolCount) {
    void *actorPoolEnd;
    int i;
    XenoActor *pooledActor;
    XenoActor **activeSlot;

    actorPoolEnd = actorPoolMemory;
    x3_XenoActorPoolCount = actorPoolCount;
    x3_XenoActorPool = actorPoolEnd;
    actorPoolEnd = (unsigned char *)actorPoolEnd + actorPoolCount * sizeof(XenoActor);
    x3_XenoActorActiveTable = actorPoolEnd;
    actorPoolEnd = (unsigned char *)actorPoolEnd + actorPoolCount * sizeof(XenoActor *);
    pooledActor = actorPoolMemory;
    for (i = 0; i < x3_XenoActorPoolCount; i++) {
        x3_XenoActorInit(pooledActor);
        pooledActor++;
    }
    if (x3_XenoActorPoolCount > 0) {
        activeSlot = x3_XenoActorActiveTable;
        i = x3_XenoActorPoolCount;
        do {
            *activeSlot++ = 0;
        } while (--i);
    }
    x3_XenoActorInitHeap(xenoActorHeapBuffer, sizeof(xenoActorHeapBuffer));
    x3_tiGlobalCollClearCounters();
    x3_XenoActorClearHoldFlag();
    xenoStepPoolReset();
    return actorPoolEnd;
}

/* Default pool init: clears the counters, sets the scale to 1.0 and initializes the pool at XenoActorDefaultPool with
 * 128 records. */
unsigned char *x3_XenoActorPoolInitDefault(void) {
    x3_tiGlobalCollClearCounters();
    x3_XenoActorSetFadeDistanceScale(1.0f);
    return x3_XenoActorPoolInit(xenoActorPoolBuffer, XENO_ACTOR_DEFAULT_COUNT);
}

/* XenoActorInitHeap: initializes RG heap 5, the heap the actor matrices are allocated from, over the given memory
 * block. */
void x3_XenoActorInitHeap(void *memory, int heapSize) {
    x3_InitRgHeap(x3_InstanceOfRgHeapById(5), memory, heapSize);
}

/* Resets an actor record to its defaults: zeroes it, sets the unit scale, alpha and fade factors, the 0xFF block fills,
 * the motion package, the light set and the collision block. */
void x3_XenoActorInit(XenoActor *actor) {
    TiMRPackage *motionPackage = XenoActorPackageB(actor);

    if (actor == 0) {
        return;
    }
    memset(actor, 0, sizeof(XenoActor));
    actor->position.w = 1.0f;
    actor->unmodeled_0a0 = 0.2f;
    actor->vector60.w = 1.0f;
    actor->alpha = 1.0f;
    actor->cameraFalloff = 1.0f;
    actor->scale.w = 1.0f;
    actor->scale.z = 1.0f;
    actor->scale.y = 1.0f;
    actor->scale.x = 1.0f;
    actor->unmodeled_0ac = 1.0f;
    actor->alphaScale = 1.0f;
    actor->unmodeled_13c = 1.0f;
    actor->sweepSpeed = 1.0f;
    actor->clipPlaneScale = 1.0f;
    actor->clipValue3 = 1.0f;
    actor->unmodeled_12c = 1.0f;
    actor->unmodeled_124 = 0.5f;
    actor->unmodeled_128 = -1.0f;
    actor->shadowKind = 0;
    actor->requestedMotionSlot = -1;
    XenoActorSlotIndex(actor) = -1;
    actor->unmodeled_0fc = 0;
    actor->clipValue = 0;
    actor->sweepPhase = 0;
    actor->sweepActive = 0;
    actor->shadowPlaneA = 0;
    actor->shadowPlaneB = 0;
    actor->groundHeight = 0;
    actor->unmodeled_130 = 0;
    actor->fadeRadius = 0;
    memset(&actor->sourceBlock, 255, sizeof(actor->sourceBlock));
    x3_tiMRPackageInit(motionPackage);
    x3_tiMRPackageSetAnimData(motionPackage, 0);
    x3_tiMRPackageSetXstHeader(motionPackage, 0);
    memset(actor->geometryMask, 255, sizeof(actor->geometryMask));
    memset(actor->partAlpha, 255, sizeof(actor->partAlpha));
    actor->partFlags = 0;
    actor->partWeights = 0;
    x3_xglLightSetDefaults(&actor->light);
    x3_mapCollisionObjectInit(actor->collision);
    actor->unmodeled_004 = 0;
    actor->unmodeled_010 = 0.3f;
}

/* Claims the first pool record whose attr bit 0 is clear: resets it, marks it live, puts it in the first free
 * active-table slot and returns it; null when the pool is full. */
XenoActor *x3_XenoActorAlloc(void) {
    unsigned int i;
    int slot;
    XenoActor *pool;
    XenoActor *actor = 0;

    for (i = 0; i < x3_XenoActorPoolCount; i++) {
        if (x3_XenoActorPool[i].attr & 1) {
            continue;
        }
        x3_XenoActorInit(&x3_XenoActorPool[i]);
        pool = x3_XenoActorPool;
        /* kept: never true (actor is still 0 here); it splits the pool reload from the attr store (decides the emitted
         * order). */
        if (actor != 0) {
            return actor;
        }
        pool[i].attr = 1;
        for (slot = 0; slot < x3_XenoActorPoolCount; slot++) {
            if (x3_XenoActorActiveTable[slot] == 0) {
                x3_XenoActorActiveTable[slot] = &pool[i];
                break;
            }
        }
        x3_XenoActorPool[i].resetFlags |= 0x200;
        return &x3_XenoActorPool[i];
    }
    return 0;
}

void x3_XenoActorSetMode(XenoActor *actor, int motionSlot);
void x3_XenoActorSetFaceMode(XenoActor *actor, int selector);
void x3_pxyUnscrambleHeader(void *header);

/* Frees and reallocates the matrix and dynamics buffers from the HRC data, rebinds the motion package to them, and
 * rebuilds the parts info when the model pack has a clamp range. Always returns 1. */
int x3_XenoActorRebuildBuffers(XenoActor *actor) {
    XenoHrc *hrc;
    PxyModelHeader *hdr;
    PxyModelHeader *modelSubPack;
    u8 *clamp;
    void *xstHeader;
    void *animData;
    void *animTable;
    void *faceData;
    void *faceTable;
    void *entryTableCRsrc;

    /* PORT: the buffers of the pose kept for the pictures between two logic frames go. */
    xenoPoseForget(actor);
    if (actor->pLocalMat != 0) {
        x3_RgHeapFree(actor->pLocalMat, x3_gXenoActorSourceFile, 214);
        actor->pLocalMat = 0;
    }
    if (actor->pGlobalMat != 0) {
        x3_RgHeapFree(actor->pGlobalMat, x3_gXenoActorSourceFile, 215);
        actor->pGlobalMat = 0;
    }
    if (actor->pBlendMat != 0) {
        x3_RgHeapFree(actor->pBlendMat, x3_gXenoActorSourceFile, 216);
        actor->pBlendMat = 0;
    }
    if (actor->pDynamics != 0) {
        x3_RgHeapFree(actor->pDynamics, x3_gXenoActorSourceFile, 217);
        actor->pDynamics = 0;
    }
    if (actor->pPartsInfo != 0) {
        x3_RgHeapFree(actor->pPartsInfo, x3_gXenoActorSourceFile, 218);
        actor->pPartsInfo = 0;
    }

    hrc = (XenoHrc *)actor->rsrc[XAct_Rsrc_XHR];
    if (hrc != 0) {
        animData = (void *)actor->rsrc[XAct_Rsrc_3];
        animTable = (void *)actor->rsrc[XAct_Rsrc_XAP];
        entryTableCRsrc = (void *)actor->rsrc[XAct_Rsrc_EntryTableC];
        xstHeader = actor->xstHeader;
        faceData = (void *)actor->rsrc[XAct_Rsrc_SlotEntry];
        faceTable = (void *)actor->rsrc[XAct_Rsrc_SlotTableB];
        actor->pLocalMat = x3_RgHeapAllocById(5, hrc->numTransform * sizeof(Matrix4), x3_gXenoActorSourceFile, 235);
        actor->pGlobalMat = x3_RgHeapAllocById(5, hrc->numTransform * sizeof(Matrix4), x3_gXenoActorSourceFile, 236);
        actor->pBlendMat = x3_RgHeapAllocById(5, hrc->numTransform * sizeof(Matrix4), x3_gXenoActorSourceFile, 237);
        if (hrc->jointRecordCount != 0) {
            /* One solver body per dynamics node (0x40 bytes on the console, the solver body of the host here). */
            actor->pDynamics = x3_RgHeapAllocById(5, hrc->jointRecordCount * sizeof(struct TiSolverState),
                                                  x3_gXenoActorSourceFile, 241);
            if (actor->pDynamics == 0) {
                x3_assertFailed(x3_gXenoActorAssertDynamicsNotNil, x3_gXenoActorSourceFile, 242);
            }
        }
        if (actor->pLocalMat == 0) {
            x3_assertFailed(x3_gXenoActorAssertLocalMatNotNil, x3_gXenoActorSourceFile, 247);
        }
        if (actor->pGlobalMat == 0) {
            x3_assertFailed(x3_gXenoActorAssertGlobalMatNotNil, x3_gXenoActorSourceFile, 248);
        }
        if (actor->pBlendMat == 0) {
            x3_assertFailed(x3_gXenoActorAssertBlendMatNotNil, x3_gXenoActorSourceFile, 249);
        }
        x3_tiMRPackageInit(XenoActorPackageB(actor));
        x3_tiMRPackageSetLocalMat(XenoActorPackageB(actor), actor->pLocalMat);
        x3_tiMRPackageSetGlobalMat(XenoActorPackageB(actor), actor->pGlobalMat);
        x3_tiMRPackageSetBlendMat(XenoActorPackageB(actor), actor->pBlendMat);
        x3_tiMRPackageSetHrcData(XenoActorPackageB(actor), (TiHrcData *)hrc);
        x3_tiMRPackageSetAnimData(XenoActorPackageB(actor), animData);
        x3_tiMRPackageSetAnimTable(XenoActorPackageB(actor), animTable);
        x3_tiMRPackageSetFaceAnimData(XenoActorPackageB(actor), faceData);
        x3_tiMRPackageSetFaceAnimTable(XenoActorPackageB(actor), faceTable);
        x3_tiMRPackageSetNodeTable(XenoActorPackageB(actor), entryTableCRsrc);
        x3_tiMRPackageSetXstHeader(XenoActorPackageB(actor), xstHeader);
        x3_tiMRPackageBindDynamics(XenoActorPackageB(actor), actor->pDynamics);
        x3_XenoActorSetMode(actor, 0);
        x3_XenoActorSetFaceMode(actor, 0);
        actor->resetFlags |= 0x200;
    }

    hdr = XenoActorModelPack(actor);
    if (hdr != 0) {
        x3_pxyUnscrambleHeader(hdr);
        modelSubPack = (PxyModelHeader *)((u8 *)hdr + hdr->subPackOffset);
        x3_pxyUnscrambleHeader(modelSubPack);
        if (modelSubPack->geometryCount != 0 && *(int *)((u8 *)modelSubPack + 248) != 0) {
            if (actor->pPartsInfo != 0) {
                x3_assertFailed(x3_gXenoActorAssertPartsInfoNull, x3_gXenoActorSourceFile, 282);
            }
            actor->partsMatrix = (u8 *)modelSubPack + modelSubPack->entryMatrixOffset;
            clamp = (u8 *)hdr + *(int *)((u8 *)hdr + 248);
            x3_tiMRPackageInit(XenoActorPackageB(actor));
            x3_tiMRPackageSetPartsMat(XenoActorPackageB(actor), actor->partsMatrix);
            x3_tiMRPackageSetPartsAnimData(XenoActorPackageB(actor), (TiPamData *)clamp);
            if (*(int *)(clamp + 12) != 0) {
                /* 12 bytes per parts state (XrgPartsState of TiPartsAnim.c: three 32-bit words on every host). */
                actor->pPartsInfo = x3_RgHeapAllocById(5, *(int *)(clamp + 12) * 12, x3_gXenoActorSourceFile, 291);
                x3_xrgPartsResetStates(XenoActorPackageB(actor));
            }
        }
    }
    return 1;
}

/* Links the child into the first free child slot of a live parent and sets child->parent; returns 1, or 0 when a record
 * is not live, the child already has a parent or the slots are full. */
int x3_XenoActorAttachChild(XenoActor *parent, XenoActor *child) {
    int i;

    if (parent != 0 && child != 0 && (parent->attr & 1) && (child->attr & 1) && child->parent == 0) {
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

/* Attaches the child like XenoActorAttachChild; its overrideMatrix is the parent's joint matrix (joint * 64 bytes into
 * jointMatrices), or null for a negative joint. */
int x3_XenoActorAppendChildOnJoint(XenoActor *parent, XenoActor *child, int joint) {
    int i;

    if (parent != 0 && child != 0 && (parent->attr & 1) && (child->attr & 1) && child->parent == 0) {
        for (i = 0; i < 8; i++) {
            if (parent->children[i] == 0) {
                if (joint >= 0) {
                    child->overrideMatrix = parent->jointMatrices + joint;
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

/* One entry of the static joint table of a hierarchy (0x40 bytes); only the joint id at +0x38 is read here. */
typedef struct TiHrcStatic {
    unsigned char unmodeled_00[0x38];
    int id;
    unsigned char unmodeled_3C[0x40 - 0x3C];
} TiHrcStatic;

/* Attaches the child to the joint with the given id: the joint is looked up in the static table of the hierarchy (an
 * index into the joint records), or by number when the hierarchy version is below 2.4. 0 when the joint is not found.
 */
int x3_XenoActorAttachChildToJoint(XenoActor *actor, XenoActor *child, int jointId) {
    TiHrcData *resource;
    TiHrcStatic *joints;
    int found;
    u32 i;

    resource = (TiHrcData *)actor->rsrc[XAct_Rsrc_XHR];
    if (resource == 0) {
        return 0;
    }
    if (resource->version < 2.4f) {
        XenoHrc *hrc = actor->pHrcData;

        if (jointId >= hrc->jointCount) {
            return 0;
        }
        return x3_XenoActorAppendChildOnJoint(
            actor, child, hrc->leadCountA + hrc->leadCountB + hrc->focus + hrc->jointRecordCount + jointId);
    }
    joints = (TiHrcStatic *)BYTE_OFFSET(resource, resource->staticOffset);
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
    return x3_XenoActorAppendChildOnJoint(actor, child,
                                          actor->pHrcData->leadCountA + actor->pHrcData->leadCountB +
                                              actor->pHrcData->focus + actor->pHrcData->jointRecordCount + found);
}

/* Stores attachSlot in the child, attaches it to the parent and returns 1; 0 on bad arguments. */
int x3_XenoActorAttachAtSlot(XenoActor *parent, XenoActor *child, int attachSlot) {
    if (parent != 0 && child != 0 && attachSlot >= 0) {
        XenoActorSlotIndex(child) = attachSlot;
        x3_XenoActorAttachChild(parent, child);
        return 1;
    }
    return 0;
}

/* Detaches the child from the parent's child slots, clears its parent, slot index and override matrix; returns 1 when
 * it was attached. */
int x3_XenoActorReleaseChild(XenoActor *parent, XenoActor *child) {
    XenoActor **childSlot;
    int n;

    if (parent != 0 && child != 0 && (parent->attr & 1) && (child->attr & 1) && child->parent != 0) {
        childSlot = parent->children;
        for (n = 0; n < 8; n++) {
            if (*childSlot == child) {
                *childSlot = 0;
                child->parent = 0;
                XenoActorSlotIndex(child) = -1;
                child->overrideMatrix = 0;
                return 1;
            }
            childSlot++;
        }
    }
    return 0;
}

/* ORs drawFlagMask into the drawFlags of every live pool record. */
/* kept: the do/while with the reloaded loop limit decides the emitted order; a plain for loop is NOTSTRICT. */
void x3_XenoActorSetFlagAll(int drawFlagMask) {
    unsigned int i;
    unsigned int loopLimit;
    unsigned int poolCountCopy;
    XenoActor *pooledActor;

    loopLimit = x3_XenoActorPoolCount;
    i = 0;
    if (loopLimit != 0) {
        poolCountCopy = loopLimit;
        pooledActor = x3_XenoActorPool;
        do {
            i++;
            if (pooledActor->attr & 1) {
                pooledActor->drawFlags |= drawFlagMask;
                loopLimit = poolCountCopy;
            }
            pooledActor++;
        } while (i < loopLimit);
    }
}

extern int x3_gXenoActorSuppressFogFlag;

/* Sets the global flag gXenoActorSuppressFogFlag (name unknown). */
void x3_actorSuppressFogThisFrame(void) {
    x3_gXenoActorSuppressFogFlag = 1;
}

/* Sets or clears bit 0x800 of state A (+0x570) by the flag; returns 1. */
int x3_XenoActorSetStateBit800(XenoActor *actor, int setBitFlag) {
    if (setBitFlag != 0) {
        x3_tiWordSetBits(XenoActorStateA(actor), 2048);
    } else {
        x3_tiWordClearBits(XenoActorStateA(actor), 2048);
    }
    return 1;
}

/* Sets the value of state A (+0x570) through tiMRStateSetValue. */
void x3_XenoActorSetBlendFrames(XenoActor *actor, float channelValue) {
    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 501);
    }
    x3_tiMRStateSetValue(XenoActorStateA(actor), channelValue);
}

/* Sets the value of state B (+0x5C0) through tiMRStateSetValue; asserts the actor is set. */
void x3_XenoActorSetFaceBlendFrames(XenoActor *actor, float channelValue) {
    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 511);
    }
    x3_tiMRStateSetValue(XenoActorStateB(actor), channelValue);
}

/* Sets flag bits 4 and 2 of state A (+0x570). */
void x3_XenoActorRequestLocalBlend(XenoActor *actor) {
    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 523);
    }
    x3_tiWordSetBits(XenoActorStateA(actor), 4);
    x3_tiWordSetBits(XenoActorStateA(actor), 2);
}

/* Clears flag bit 4 and sets bit 2 of state A (+0x570). */
void x3_XenoActorRequestGlobalBlend(XenoActor *actor) {
    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 536);
    }
    x3_tiWordClearBits(XenoActorStateA(actor), 4);
    x3_tiWordSetBits(XenoActorStateA(actor), 2);
}

/* Sets flag bits 4 and 2 of state B (+0x5C0): requests a blend of the local matrices on the face channel (twin of
 * XenoActorRequestLocalBlend); it does not switch the channel on. */
void x3_XenoActorRequestLocalBlendB(XenoActor *actor) {
    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 547);
    }
    x3_tiWordSetBits(XenoActorStateB(actor), 4);
    x3_tiWordSetBits(XenoActorStateB(actor), 2);
}

/* Clears flag bit 4 and sets bit 2 of state B (+0x5C0): requests a blend of the global matrices on the face channel
 * (twin of XenoActorRequestGlobalBlend); it does not switch the channel off. */
void x3_XenoActorRequestGlobalBlendB(XenoActor *actor) {
    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 558);
    }
    x3_tiWordClearBits(XenoActorStateB(actor), 4);
    x3_tiWordSetBits(XenoActorStateB(actor), 2);
}

void x3_tiMRStateSetRange(void *state, int start, int end);
void x3_tiMRPackageSelectEntryB(TiMRPackage *pMRPackage, int index);
void x3_tiDrawCollisionDrawObjectRing(const Vector4 *position, const unsigned int *pCol, float scale);
void x3_XenoActorUpdateJointAttach(XenoActor *actor);
void x3_XenoActorUpdateTree(XenoActor *actor);
void x3_tiMRStateSetPosition(TiMRState *motionState, float position);
void x3_tiMtnBlendSwapLocal(TiMRPackage *pMRPackage, int *blendStateFlags);
void x3_tiMtnBlendSwapGlobal(TiMRPackage *pMRPackage, int *blendStateFlags);

/* Clears flag bits 2 and 64 of both states (A and B). */
void x3_XenoActorResetChannelFlags(XenoActor *actor) {
    x3_tiWordClearBits(XenoActorStateA(actor), 2);
    x3_tiWordClearBits(XenoActorStateA(actor), 64);
    x3_tiWordClearBits(XenoActorStateB(actor), 2);
    x3_tiWordClearBits(XenoActorStateB(actor), 64);
}

/* Clears the anim table, the anim data and the xst header of package B (+0x560). */
void x3_XenoActorClearChannel(XenoActor *actor) {
    x3_tiMRPackageSetAnimTable(XenoActorPackageB(actor), 0);
    x3_tiMRPackageSetAnimData(XenoActorPackageB(actor), 0);
    x3_tiMRPackageSetXstHeader(XenoActorPackageB(actor), 0);
}

void x3_XenoActorWrapRotation(XenoActor *actor);
void x3_tiMRPackageSetAnimTableAndEntry(TiMRPackage *pMRPackage, OffsetTable *animTable, unsigned int animEntryIndex);

/* Selects motion slot motionSlot of motion table 0 and resets the play position to the start of its range (its end when
 * playing backwards). */
void x3_XenoActorSetMode(XenoActor *actor, int motionSlot) {
    TiOffsetEntry *motionKey;

    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 589);
    }
    actor->requestedMotionSlot = -1;
    actor->currentMotionSlot = motionSlot;
    actor->currentMotionTable = 0;
    x3_tiMRPackageSetAnimTableAndEntry(XenoActorPackageB(actor), actor->rsrc[XAct_Rsrc_XAP], (short)motionSlot);
    actor->resetFlags &= ~0x40;
    x3_tiWordClearBits(XenoActorStateA(actor), 8);
    x3_tiWordClearBits(XenoActorStateB(actor), 8);
    motionKey = actor->motionKeys[0];
    if (motionKey != 0) {
        if (XenoActorStateA(actor)->speed < 0.0f) {
            actor->frame = motionKey->rangeMax;
        } else {
            actor->frame = motionKey->rangeMin;
        }
        x3_tiMRStateSetPosition(XenoActorStateA(actor), actor->frame);
        if (!(actor->resetFlags & 0x10)) {
            if (XenoActorStateA(actor)->motionFlags & 2) {
                x3_tiMtnBlendSwapLocal(XenoActorPackageB(actor), &XenoActorStateA(actor)->motionFlags);
                x3_tiMtnBlendSwapGlobal(XenoActorPackageB(actor), &XenoActorStateA(actor)->motionFlags);
                actor->resetFlags |= 0x10;
            }
        }
    }
}

/* Calls XenoActorSetMode only when motionSlot is not the current slot. */
void x3_XenoActorCheckMode(XenoActor *actor, int motionSlot) {
    if (actor->currentMotionSlot != motionSlot) {
        x3_XenoActorSetMode(actor, motionSlot);
    }
}

/* Sets the play range of state A (stateFlags) and clamps the play position into [start, end]: outside it, a backward
 * motion (speed < 0) restarts from end and a forward one from start. */
void x3_XenoActorSetPlayRange(XenoActor *actor, int playStart, int playEnd) {
    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 647);
    }
    actor->resetFlags |= 0x40;
    if (actor->frame < playStart || playEnd < actor->frame) {
        if (XenoActorStateA(actor)->speed < 0.0f) {
            actor->frame = playEnd;
        } else {
            actor->frame = playStart;
        }
    }
    x3_tiMRStateSetRange(XenoActorStateA(actor), playStart, playEnd);
}

void x3_XenoActorConvertSourceRecord(XenoMotionState *record);

/* Sets the frame to the first range bound of state A and converts state A's source record. */
void x3_XenoActorRewindToRange(XenoActor *actor) {
    actor->frame = XenoActorStateA(actor)->rangeMin;
    x3_XenoActorConvertSourceRecord((XenoMotionState *)XenoActorStateA(actor));
}

/* Like XenoActorSetMode, with motion table motionTableIndex (0..3); does nothing for an index of 4 or more. */
void x3_XenoActorSetModeInSlot(XenoActor *actor, u32 motionTableIndex, int motionSlot) {
    TiOffsetEntry *motionKey;

    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 677);
    }
    if (motionTableIndex >= 4) {
        return;
    }
    actor->requestedMotionSlot = -1;
    actor->currentMotionSlot = motionSlot;
    actor->currentMotionTable = motionTableIndex;
    x3_tiMRPackageSetAnimTableAndEntry(XenoActorPackageB(actor), actor->rsrc[XAct_Rsrc_XAP + motionTableIndex],
                                       (short)motionSlot);
    actor->resetFlags &= ~0x40;
    x3_tiWordClearBits(XenoActorStateA(actor), 8);
    x3_tiWordClearBits(XenoActorStateB(actor), 8);
    motionKey = actor->motionKeys[0];
    if (motionKey != 0) {
        if (XenoActorStateA(actor)->speed < 0.0f) {
            actor->frame = motionKey->rangeMax;
        } else {
            actor->frame = motionKey->rangeMin;
        }
        x3_tiMRStateSetPosition(XenoActorStateA(actor), actor->frame);
        if (!(actor->resetFlags & 0x10)) {
            if (XenoActorStateA(actor)->motionFlags & 2) {
                x3_tiMtnBlendSwapLocal(XenoActorPackageB(actor), &XenoActorStateA(actor)->motionFlags);
                x3_tiMtnBlendSwapGlobal(XenoActorPackageB(actor), &XenoActorStateA(actor)->motionFlags);
                actor->resetFlags |= 0x10;
            }
        }
    }
}

/* Selects entry `selector` of package B (shadowB) and stores it as a halfword at +0x500, then copies the entry's range
 * minimum into the cached float at +0x4FC. When state B (+0x5C0) has bit 2 and the blend is not swapped yet, the blend
 * is swapped in and 0x10 is set. */
void x3_XenoActorSetFaceMode(XenoActor *actor, int selector) {
    TiOffsetEntry *selectorEntry;
    float selectorRangeMin;

    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 725);
    }
    actor->selectedEntry = selector;
    x3_tiMRPackageSelectEntryB(XenoActorPackageB(actor), (short)selector);
    selectorEntry = actor->motionKeys[2];
    if (selectorEntry != 0) {
        selectorRangeMin = selectorEntry->rangeMin;
        actor->selectorRangeMin = selectorRangeMin;
        x3_tiMRStateSetPosition(XenoActorStateB(actor), selectorRangeMin);
        if (!(actor->resetFlags & 0x10) && (XenoActorStateB(actor)->motionFlags & 2)) {
            x3_tiMtnBlendSwapLocal(XenoActorPackageB(actor), &XenoActorStateB(actor)->motionFlags);
            x3_tiMtnBlendSwapGlobal(XenoActorPackageB(actor), &XenoActorStateB(actor)->motionFlags);
            actor->resetFlags |= 0x10;
        }
    }
}

/* Requests a mode for the actor: stores the mode as a halfword at +0x4F8. */
void x3_XenoActorRequestMode(XenoActor *actor, int requestedMode) {
    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 754);
    }
    actor->requestedMotionSlot = requestedMode;
}

/* Returns 1 when state A (stateFlags) has bit 8 set, else 0. */
int x3_XenoActorIsDone(XenoActor *actor) {
    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 765);
    }
    if ((XenoActorStateA(actor)->motionFlags & 8) != 0) {
        return 1;
    }
    return 0;
}

typedef struct XenoSubPack {
    u8 unmodeled_00[0x60];
    int matrixCount;
    u8 unmodeled_64[0x4];
    int matrixOffset;
} XenoSubPack;

typedef struct XenoPlacement {
    u8 unmodeled_00[0x14];
    int count;
    int dataOffset;
} XenoPlacement;

typedef struct XenoPlacementRecord {
    float translate[3];
    float rotate[3];
    float scale[3];
} XenoPlacementRecord;

typedef struct XenoMatrixSlot {
    float matrix[15];
    u32 flags;
} XenoMatrixSlot;

void x3_tiVu0LoadIdentityMatrix(void);
void x3_xglCurMulTranslate(float *translate);
void x3_xglCurMulRotateX(float angle);
void x3_xglCurMulRotateY(float angle);
void x3_xglCurMulRotateZ(float angle);
void x3_xglCurMulScaleXYZ(float *scale);

/* Stores the matrices of a placement list: for each record with a valid translate, builds its transform on the matrix
 * stack (translate, then rotate Z, Y, X, then scale), saves it in matrix slot i and sets the slot's flag bit 1. Does
 * nothing when the count differs from the sub-pack's matrix count. */
void x3_XenoActorApplyPlacementMatrices(XenoActor *actor, XenoPlacement *placement, int frame) {
    XenoRsrcHeader *rsrcHeader;
    XenoSubPack *subPack;
    XenoMatrixSlot *matrices;
    XenoPlacementRecord placementRecord;
    u8 *cursor;
    u32 i;

    rsrcHeader = (XenoRsrcHeader *)actor->rsrc[0];
    if (placement->count == 0) {
        return;
    }
    x3_pxyUnscrambleHeader(rsrcHeader);
    subPack = (XenoSubPack *)((u8 *)rsrcHeader + rsrcHeader->subPackOffset);
    x3_pxyUnscrambleHeader(subPack);
    if (placement->count != subPack->matrixCount) {
        return;
    }
    matrices = (XenoMatrixSlot *)((u8 *)subPack + subPack->matrixOffset);
    cursor = (u8 *)placement + placement->dataOffset;
    for (i = 0; i < placement->count; i++) {
        x3_tiMotionReadAnimatedValues(placementRecord.translate, &cursor, frame, 9);
        if (placementRecord.translate[0] > -99999.0f) {
            x3_tiVu0LoadIdentityMatrix();
            if (placementRecord.translate[0] != 0.0f || placementRecord.translate[1] != 0.0f ||
                placementRecord.translate[2] != 0.0f) {
                x3_xglCurMulTranslate(placementRecord.translate);
            }
            if (placementRecord.rotate[2] != 0.0f) {
                x3_xglCurMulRotateZ(placementRecord.rotate[2]);
            }
            if (placementRecord.rotate[1] != 0.0f) {
                x3_xglCurMulRotateY(placementRecord.rotate[1]);
            }
            if (placementRecord.rotate[0] != 0.0f) {
                x3_xglCurMulRotateX(placementRecord.rotate[0]);
            }
            x3_xglCurMulScaleXYZ(placementRecord.scale);
            x3_xglCurMatrixGet(&matrices[i]);
            matrices[i].flags |= 1;
        }
    }
}

/* The tag of a cluster entry, "CLST" in the file (the assert of XenoActorApplyClusterEntry prints it). */
#define XENO_CLUSTER_TAG_CLST 0x54534C43

typedef struct XenoClusterEntry {
    int tag;
    int startFrame;
    int endFrame;
    int stride;
    u8 unmodeled_010[0x38 - 0x10];
    int flag;
    int dataOffset;
} XenoClusterEntry;

typedef struct XenoCluster {
    u8 unmodeled_00[8];
    int count;
    u8 unmodeled_0C[0x40 - 0x0C];
    XenoClusterEntry entries[0];
} XenoCluster;

typedef struct XenoPlacementTail {
    u8 unmodeled_00[0x1C];
    int countB;
    int dataOffsetB;
} XenoPlacementTail;

/* Applies the cluster of the actor's motion frame: finds the cluster entry whose frame range holds actor->frame, sets
 * the actor's position, rotation and scale from its placement record, stores the matrices and the two alpha/visibility
 * flags. */
void x3_XenoActorApplyClusterEntry(XenoActor *actor) {
    XenoCluster *cluster;
    XenoClusterEntry *clusterEntry;
    XenoPlacementRecord placementRecord;
    float visualParams[16];
    u8 *placement;
    u8 *entryFixedEnd;
    u8 *cursor;
    float frame;
    u32 k;
    int t;

    /* The object animation at +0x53C is the xst header in the rebuild and the cluster block here. */
    cluster = (XenoCluster *)actor->xstHeader;
    if (cluster == 0 || actor->rsrc[XAct_Rsrc_XHR] != 0) {
        return;
    }
    clusterEntry = cluster->entries;
    for (k = 0; k < cluster->count; k++) {
        if (clusterEntry->tag != XENO_CLUSTER_TAG_CLST) {
            printf(x3_gXenoClusterTagErrorFormat, ((u8 *)&clusterEntry->tag)[0], ((u8 *)&clusterEntry->tag)[1],
                   ((u8 *)&clusterEntry->tag)[2], ((u8 *)&clusterEntry->tag)[3]);
            return;
        }
        frame = actor->frame;
        if ((float)clusterEntry->startFrame <= frame && frame <= (float)clusterEntry->endFrame) {
            if (clusterEntry->flag != 1) {
                return;
            }
            t = (int)(frame - (float)clusterEntry->startFrame);
            placement = (u8 *)cluster + clusterEntry->dataOffset;
            cursor = placement + 96;
            x3_tiMotionReadAnimatedValues(placementRecord.translate, &cursor, t, 9);
            if (-99999.0f < placementRecord.translate[0]) {
                actor->position.x = placementRecord.translate[0];
                actor->position.y = placementRecord.translate[1];
                actor->position.z = placementRecord.translate[2];
                actor->rotation.x = placementRecord.rotate[0];
                actor->rotation.y = placementRecord.rotate[1];
                actor->rotation.z = placementRecord.rotate[2];
                actor->scale.x = placementRecord.scale[0];
                actor->scale.y = placementRecord.scale[1];
                actor->scale.z = placementRecord.scale[2];
            }
            x3_XenoActorApplyPlacementMatrices(actor, (XenoPlacement *)placement, t);
            if (((XenoPlacementTail *)placement)->countB == 0) {
                return;
            }
            cursor = placement + ((XenoPlacementTail *)placement)->dataOffsetB;
            x3_tiMotionReadAnimatedValues(visualParams, &cursor, t, 15);
            actor->alpha = visualParams[0];
            if (visualParams[0] < 0.999f) {
                actor->drawFlags |= 0x10000;
            } else {
                actor->drawFlags &= 0xFFFEFFFF;
            }
            if (0.99999f < visualParams[1]) {
                actor->drawFlags |= 0x1000;
            } else {
                actor->drawFlags &= 0xFFFFEFFF;
            }
            return;
        }
        /* kept: 176 is the fixed part of a cluster entry, the stride is added after it */
        entryFixedEnd = (u8 *)clusterEntry + 176;
        clusterEntry = (XenoClusterEntry *)(entryFixedEnd + clusterEntry->stride);
    }
}

void x3_tiMRPackageAdvanceFrame(TiMRPackage *pMRPackage);
void x3_xrgPartsAdvance(Matrix4 *matrices, TiMRPackage *pPack);
void x3_xrgPartsEvalShown(Matrix4 *matrices, s32 matrixCount, const TiMRPackage *pPack, const f32 *fromTimes,
                          const f32 *logicTimes, const f32 *weights, f32 r);
void x3_nmlModelSetPartMatrices(Matrix *storedValue);
static uint64_t xenoTickDrawLogic;

/* PORT: per-actor animated parts (.pam / TiPartsAnim) sub-frame interpolation state.
 * Mirrors XrgPartsState in TiPartsAnim.c (three 32-bit words: flagBits, time, weight). */
typedef struct XenoPartsStateWord {
    s32 flagBits;
    f32 time;
    f32 weight;
} XenoPartsStateWord;

#define XENO_PARTS_RECORDS 16
#define XENO_PARTS_SLOTS 2048

typedef struct XenoPartsRecord {
    const XenoActor *actor;
    uint64_t logic;
    const TiPamData *pamData;
    int count;
    int offset;
    int continuing;
} XenoPartsRecord;

static XenoPartsRecord xenoPartsRecords[XENO_PARTS_RECORDS];
static int xenoPartsRecordCount;
static f32 xenoPartsFromTime[XENO_PARTS_SLOTS];
static f32 xenoPartsLogicTime[XENO_PARTS_SLOTS];
static f32 xenoPartsWeight[XENO_PARTS_SLOTS];
static int xenoPartsSlotsUsed;

static void xenoPartsResetAll(void) {
    xenoPartsRecordCount = 0;
    xenoPartsSlotsUsed = 0;
}

static void xenoPartsForget(const XenoActor *actor) {
    int i;

    for (i = 0; i < xenoPartsRecordCount; i++) {
        if (xenoPartsRecords[i].actor == actor) {
            xenoPartsRecords[i].logic = ~(uint64_t)0;
            xenoPartsRecords[i].continuing = 0;
        }
    }
}

static void xenoPartsKeep(XenoActor *actor) {
    const uint64_t logic = x3_xglStepLogicFrame();
    const TiMRPackage *pack = XenoActorPackageB(actor);
    const TiPamData *pam;
    const XenoPartsStateWord *states;
    XenoPartsRecord *rec = 0;
    int count, i;

    if (!zstep_active() || x3_StepDrawRun || actor == 0 || pack == 0 || pack->pamData == 0 || pack->partsStates == 0) {
        return;
    }
    pam = pack->pamData;
    count = pam->animPartCount;
    if (count <= 0 || count > XENO_PARTS_SLOTS) {
        return;
    }
    states = (const XenoPartsStateWord *)pack->partsStates;
    for (i = 0; i < xenoPartsRecordCount; i++) {
        if (xenoPartsRecords[i].actor == actor) {
            rec = &xenoPartsRecords[i];
            break;
        }
    }
    if (rec != 0 && rec->pamData == pam && rec->count == count && rec->logic != ~(uint64_t)0 &&
        rec->logic + 1 == logic) {
        for (i = 0; i < count; i++) {
            xenoPartsFromTime[rec->offset + i] = xenoPartsLogicTime[rec->offset + i];
            xenoPartsLogicTime[rec->offset + i] = states[i].time;
            xenoPartsWeight[rec->offset + i] = states[i].weight;
        }
        rec->logic = logic;
        rec->continuing = 1;
        return;
    }
    if (rec != 0 && rec->count == count) {
        for (i = 0; i < count; i++) {
            xenoPartsFromTime[rec->offset + i] = states[i].time;
            xenoPartsLogicTime[rec->offset + i] = states[i].time;
            xenoPartsWeight[rec->offset + i] = states[i].weight;
        }
        rec->pamData = pam;
        rec->logic = logic;
        rec->continuing = 0;
        return;
    }
    if (xenoPartsRecordCount >= XENO_PARTS_RECORDS || xenoPartsSlotsUsed + count > XENO_PARTS_SLOTS) {
        return;
    }
    rec = &xenoPartsRecords[xenoPartsRecordCount++];
    rec->actor = actor;
    rec->pamData = pam;
    rec->count = count;
    rec->offset = xenoPartsSlotsUsed;
    xenoPartsSlotsUsed += count;
    for (i = 0; i < count; i++) {
        xenoPartsFromTime[rec->offset + i] = states[i].time;
        xenoPartsLogicTime[rec->offset + i] = states[i].time;
        xenoPartsWeight[rec->offset + i] = states[i].weight;
    }
    rec->logic = logic;
    rec->continuing = 0;
}

static Matrix *xenoPartsEvalForDraw(const XenoActor *actor, const PxyModelHeader *modelSubPack) {
    const TiMRPackage *pack;
    const XenoPartsRecord *rec = 0;
    Matrix4 *shown;
    Matrix4 savedCur;
    int i, matrixCount;

    if (!zstep_active() || x3_StepShown >= 1.0f || actor == 0 || actor->motionPartsMat == 0 || actor->partsMatrix == 0 ||
        modelSubPack == 0) {
        return 0;
    }
    pack = (const TiMRPackage *)&actor->motionPack;
    if (pack->pamData == 0) {
        return 0;
    }
    for (i = 0; i < xenoPartsRecordCount; i++) {
        if (xenoPartsRecords[i].actor == actor && xenoPartsRecords[i].continuing &&
            xenoPartsRecords[i].pamData == pack->pamData && xenoPartsRecords[i].logic == xenoTickDrawLogic) {
            rec = &xenoPartsRecords[i];
            break;
        }
    }
    if (rec == 0) {
        return 0;
    }
    matrixCount = (int)modelSubPack->geometryCount;
    if (matrixCount <= 0 || matrixCount > 1024) {
        return 0;
    }
    shown = (Matrix4 *)x3_nml_frame_alloc((size_t)matrixCount * sizeof(Matrix4));
    if (shown == 0) {
        return 0;
    }
    memcpy(shown, actor->partsMatrix, (size_t)matrixCount * sizeof(Matrix4));
    memcpy(savedCur, x3_xglCurMatrix, sizeof(savedCur));
    x3_xrgPartsEvalShown(shown, matrixCount, pack, &xenoPartsFromTime[rec->offset], &xenoPartsLogicTime[rec->offset],
                         &xenoPartsWeight[rec->offset], x3_StepShown);
    memcpy(x3_xglCurMatrix, savedCur, sizeof(savedCur));
    return (Matrix *)shown;
}

/*
 * PORT: the poses of the pictures between two logic frames. A frame shorter than a logic frame
 * (zstep.h) shows each actor's pose at the part of the logic frame that its picture reaches
 * (x3_StepShown). The motion clocks, the blends between motions and the hair and coats stay the
 * logic's: the update of a logic frame keeps what it produced its pose from (xenoPoseKeep, before
 * x3_tiMRPackageAdvanceFrame): the package with the clock positions it posed, its local and world
 * matrices and the points of its dynamics as the update found them, and the state of the random
 * generator that the wind reads. A picture at r below 1 mixes the joints the update found (the
 * pose of the logic frame before) with the logic frame's own joints by r (xenoPoseMix): the original
 * only showed the poses of its logic frames, and the update run again for a moment between two
 * of them cannot follow them, since a blend between motions and the hair and coats advance by
 * whole logic frames (each logic frame started fast and ended slow). At r 1 the update runs again
 * on a copy (the step check of X3_STEP_POSE) and gives the logic frame's own pose. Nothing of the
 * actor, of its buffers or of the random generator changes; the matrices produced are those that
 * the picture draws.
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
    const void *entry;                    /* the motion data that the state played */
    float from;                           /* the position posed by the logic frame before */
    float frame;                          /* the position posed by the logic frame */
    float after;                          /* the position that the logic frame's advance left */
    float advance;                        /* the advance of the logic frame: the speed times the global step */
    float lower, upper;                   /* the range that the advance wraps at */
    float wayAdvance, wayLower, wayUpper; /* the same of the logic frame before, for a way to a limit */
    unsigned char way;     /* 0: no way (shown at the logic frame's position), 1: along, 2: on to a limit */
    unsigned char wrapped; /* the logic frame's advance started the clock over */
} XenoPoseClock;

/* Flag bit 0x800 of resetFlags (+0x4EC): set by XenoActorWrapRotation; the next update only snapshots the joint rows.
 */
#define XENO_FLAG_SKIP_DELTA 0x800

typedef struct XenoPoseRecord {
    XenoActor *actor;
    uint64_t logic;    /* the logic frame of the pose kept, ~0 for none */
    uint64_t cutLogic; /* the logic frame on which this actor snapped/cut, ~0 for none */
    TiMRPackage pack;
    int matrices, dynamics;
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
static TiSolverState xenoPoseDynamics[XENO_POSE_MATRICES_MAX];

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
    xenoPartsForget(actor);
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

static void xenoPoseMarkCut(XenoActor *actor) {
    const uint64_t logic = x3_xglStepLogicFrame();
    XenoPoseRecord *record;

    if (!zstep_active() || x3_StepDrawRun || actor == 0) {
        return;
    }
    record = xenoPoseRecordFor(actor, logic);
    if (record != 0) {
        record->cutLogic = logic;
    }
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
    const uint64_t logic = x3_xglStepLogicFrame();
    TiMRPackage *pack = XenoActorPackageB(actor);
    XenoPoseRecord *record;
    int matrices = 0, dynamics = 0, continuing;
    size_t bytes;

    if (!zstep_active() || x3_StepDrawRun) {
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
        dynamics = pack->dynMat != 0 ? (int)actor->pHrcData->jointRecordCount : 0;
    }
    {
        const int continuingBefore = record->logic != ~(uint64_t)0 && record->logic + 1 == logic;
        const int cut = !continuingBefore || pack->solverPassCount >= 2 || record->cutLogic == logic;

        if (cut) {
            record->cutLogic = logic;
        }
        continuing = !cut;
    }
    xenoPoseClockKeep(&record->clock[0], &pack->bodyAnimBlend,
                      pack->bodyAnimEntry != 0 ? (const void *)pack->bodyAnimEntry
                                               : (pack->xstData != 0 ? pack->xstData : (const void *)pack->pamData),
                      continuing);
    xenoPoseClockKeep(&record->clock[1], &pack->faceAnimBlend, pack->faceAnimEntry, continuing);
    record->logic = ~(uint64_t)0;
    bytes = ((size_t)matrices * 2 + (pack->placeMat != 0 ? 1 : 0)) * sizeof(XenoMatrix) +
            (size_t)dynamics * sizeof(TiSolverState);
    if (matrices > XENO_POSE_MATRICES_MAX || dynamics > XENO_POSE_MATRICES_MAX ||
        xenoPoseArenaUsed + bytes > XENO_POSE_ARENA) {
        return;
    }
    record->pack = *pack;
    record->matrices = matrices;
    record->dynamics = dynamics;
    record->at = xenoPoseArenaUsed;
    if (matrices > 0) {
        unsigned char *kept = xenoPoseArena + xenoPoseArenaUsed;
        const size_t matrixBytes = (size_t)matrices * sizeof(XenoMatrix);
        /* PORT: if a global motion blend swapped pack->globalMat and pack->blendMat since the last
         * advance (actor->resetFlags & 0x10 with TI_MTN_BLEND_RUNNING (0x2) set and
         * TI_MTN_BLEND_LOCAL (0x4) clear on the active blend state), pack->blendMat holds the
         * previous logic frame's global pose while pack->globalMat holds the stale buffer. */
        const int globalSwapped =
            (actor->resetFlags & 0x10) != 0 && pack->blendMat != 0 &&
            (((pack->bodyAnimBlend.motionFlags & 0x6) == 0x2) || ((pack->faceAnimBlend.motionFlags & 0x6) == 0x2));

        memcpy(kept, pack->localMat, matrixBytes);
        memcpy(kept + matrixBytes, globalSwapped ? pack->blendMat : pack->globalMat, matrixBytes);
        if (dynamics > 0) {
            memcpy(kept + matrixBytes * 2, pack->dynMat, (size_t)dynamics * sizeof(TiSolverState));
        }
    }
    record->place = pack->placeMat != 0;
    if (record->place) {
        memcpy(xenoPoseArena + xenoPoseArenaUsed + bytes - sizeof(XenoMatrix), pack->placeMat, sizeof(XenoMatrix));
    }
    xenoPoseArenaUsed += bytes;
    record->rand = x3_xglRandStateGet();
    record->logic = logic;
}

/* What the advance of the logic frame did to one clock. */
static void xenoPoseClockAdvanced(XenoPoseClock *clock, const TiMRState *state, float before, float lower,
                                  float upper) {
    clock->after = state->position;
    clock->advance = state->speed * x3_xglStudioGetCamera2(0)->defaultScale;
    clock->lower = lower;
    clock->upper = upper;
    clock->wrapped = (clock->advance >= 0.0f && state->position < before) ||
                     (clock->advance < 0.0f && state->position > before);
}

/* After the update's advance of the clocks (x3_XenoActorUpdateTree). */
static void xenoPoseAdvanced(XenoActor *actor, int advancedA, float beforeA, int advancedB, float beforeB) {
    XenoPoseRecord *record;
    TiMRPackage *pack = XenoActorPackageB(actor);

    if (!zstep_active() || x3_StepDrawRun || (record = xenoPoseFind(actor)) == 0 ||
        record->logic != x3_xglStepLogicFrame()) {
        return;
    }
    if (advancedA) {
        float lower = (float)pack->bodyAnimBlend.rangeMin, upper = (float)pack->bodyAnimBlend.rangeMax;

        if (pack->bodyAnimEntry == 0 && pack->pamData != 0) {
            lower = (float)pack->pamData->lowerLimit;
            upper = (float)pack->pamData->upperLimit;
        }
        xenoPoseClockAdvanced(&record->clock[0], &pack->bodyAnimBlend, beforeA, lower, upper);
    }
    if (advancedB) {
        xenoPoseClockAdvanced(&record->clock[1], &pack->faceAnimBlend, beforeB, (float)pack->faceAnimBlend.rangeMin,
                              (float)pack->faceAnimBlend.rangeMax);
    }
}

/* The position of a clock that a picture at r shows (see above). */
float x3_XenoActorPoseMoment(int way, float from, float frame, float advance, float lower, float upper, float r) {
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
    return x3_XenoActorPoseMoment(clock->way, clock->from, clock->frame, clock->wayAdvance, clock->wayLower,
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
    return zgs_console_sqrt(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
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
        int degenerate = 0;

        for (row = 0; row < 3; row++) {
            if (xenoRowLength(a[row]) <= 1.0e-6f || xenoRowLength(b[row]) <= 1.0e-6f) {
                degenerate = 1;
                break;
            }
        }
        if (degenerate) {
            joints[j] = logic[j];
            continue;
        }
        for (row = 0; row < 3; row++) {
            const float lengthBefore = xenoRowLength(a[row]);
            const float lengthLogic = xenoRowLength(b[row]);
            const float length = lengthBefore + (lengthLogic - lengthBefore) * r;
            float mixed;

            for (column = 0; column < 3; column++) {
                m[row][column] = a[row][column] + (b[row][column] - a[row][column]) * r;
            }
            mixed = xenoRowLength(m[row]);
            if (mixed > 1.0e-6f) {
                const float scale = zgs_console_div(length, mixed);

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

/* Produces the pose at r of a kept pose into joints (its count of matrices). Below r 1 the joints
 * mix the pose before and the logic frame's pose (logicJoints, xenoPoseMix). At r 1 the update of
 * the logic frame runs again on a copy (see above). */
static void xenoPoseSolve(const XenoPoseRecord *record, float r, XenoMatrix *joints, const XenoMatrix *logicJoints) {
    TiMRPackage pack = record->pack;
    const unsigned char *kept = xenoPoseArena + record->at;
    const size_t matrixBytes = (size_t)record->matrices * sizeof(XenoMatrix);
    const unsigned long long rand = x3_xglRandStateGet();
    XenoMatrix place;
    Matrix4 current;

    memcpy(current, x3_xglCurMatrix, sizeof(current));
    pack.bodyAnimBlend.position = xenoPoseMoment(&record->clock[0], r);
    pack.faceAnimBlend.position = xenoPoseMoment(&record->clock[1], r);
    if (record->place) {
        memcpy(&place, kept + matrixBytes * 2 + (size_t)record->dynamics * sizeof(TiSolverState), sizeof(place));
        pack.placeMat = (Matrix4 *)&place;
    }
    x3_xglRandStateSet(record->rand);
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
            memcpy(xenoPoseDynamics, kept + matrixBytes * 2, (size_t)record->dynamics * sizeof(TiSolverState));
        }
        pack.localMat = (Matrix4 *)xenoPoseLocal;
        pack.globalMat = (Matrix4 *)joints;
        pack.dynMat = record->dynamics > 0 ? xenoPoseDynamics : 0;
        x3_tiMRPackageAdvanceFrame(&pack);
    }
    x3_xglRandStateSet(rand);
    memcpy(x3_xglCurMatrix, current, sizeof(current));
}

/* Switches to the motion slot requested with XenoActorRequestMode once the current one is done, keeps state bit 0x400
 * in step with reset flag 0x4000 and advances the motion packages of an HRC actor. */
void x3_XenoActorApplyRequestedMode(XenoActor *actor) {
    XenoRsrcHeader *resourceHeader;

    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 910);
    }
    if (actor->requestedMotionSlot >= 0) {
        if (x3_XenoActorIsDone(actor)) {
            x3_XenoActorRequestLocalBlend(actor);
            x3_XenoActorSetMode(actor, actor->requestedMotionSlot);
            actor->requestedMotionSlot = -1;
        }
    }
    if (actor->resetFlags & 0x4000) {
        x3_tiWordSetBits(XenoActorStateA(actor), 1024);
    } else {
        x3_tiWordClearBits(XenoActorStateA(actor), 1024);
    }
    if (actor->pHrcData != 0) {
        actor->resetFlags &= ~0x80;
        actor->currentMatrix = actor->localMatrix;
    }
    /* PORT: what the pictures between two logic frames produce the pose again from. */
    xenoPoseKeep(actor);
    if (actor->pHrcData != 0) {
        x3_tiMRPackageAdvanceFrame(XenoActorPackageB(actor));
        if ((XenoActorStateA(actor)->motionFlags & 0x20) || (XenoActorStateB(actor)->motionFlags & 0x20)) {
            actor->resetFlags |= 0x80;
        }
    }
    if (actor->motionPartsMat != 0) {
        resourceHeader = (XenoRsrcHeader *)actor->rsrc[0];
        if (resourceHeader != 0) {
            /* PORT: keep per-part times before advancing for sub-frame interpolation at >30 FPS. */
            xenoPartsKeep(actor);
            /* The original also loaded the word at +96 of the sub-pack into a third argument register, which
             * xrgPartsAdvance does not read. */
            x3_xrgPartsAdvance((Matrix4 *)actor->partsMatrix, XenoActorPackageB(actor));
        }
    }
    actor->resetFlags &= ~0x10;
    x3_tiWordClearBits(XenoActorStateA(actor), 16);
}

/* Returns 1 when the motion range motionRangeIndex of motionSlot's table exists and its rangeMin is not above its
 * rangeMax; otherwise 0. */
int x3_XenoActorSlotRangeValid(XenoActor *actor, int motionSlot, unsigned int motionRangeIndex) {
    OffsetTable *motionTable;
    TiOffsetEntry *motionRangeEntry;

    motionTable = XenoActorSlotTable(actor, motionSlot);
    if (motionTable == 0) {
        return 0;
    }
    if (motionRangeIndex >= motionTable->count) {
        return 0;
    }
    motionRangeEntry = (TiOffsetEntry *)BYTE_OFFSET(motionTable, *(motionTable->entryOffsets + motionRangeIndex));
    if (motionRangeEntry->rangeMin <= motionRangeEntry->rangeMax) {
        return 1;
    }
    return 0;
}

/* XenoActorSetHoldFlag: sets the global update hold XenoActorHoldFlag; XenoActorDoit skips every tree update while it
 * is set. */
void x3_XenoActorSetHoldFlag(void) {
    x3_XenoActorHoldFlag = 1;
}

/* XenoActorClearHoldFlag: clears the global update hold XenoActorHoldFlag; XenoActorPoolInit clears it when the pool is
 * built. */
void x3_XenoActorClearHoldFlag(void) {
    x3_XenoActorHoldFlag = 0;
}

/* Frees the actor's buffers, clears its active-table entry and its slot in the parent's children, detaches its children
 * and re-initialises the record. Asserts when the actor is not in the active table. */
void x3_XenoActorRelease(XenoActor *actor) {
    int i;
    int j;
    int found;
    XenoActor *parent;

    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 1016);
    }
    /* PORT: the buffers of the pose kept for the pictures between two logic frames go. */
    xenoPoseForget(actor);
    if (actor->pLocalMat != 0) {
        x3_RgHeapFree(actor->pLocalMat, x3_gXenoActorSourceFile, 1018);
        actor->pLocalMat = 0;
    }
    if (actor->pGlobalMat != 0) {
        x3_RgHeapFree(actor->pGlobalMat, x3_gXenoActorSourceFile, 1019);
        actor->pGlobalMat = 0;
    }
    if (actor->pBlendMat != 0) {
        x3_RgHeapFree(actor->pBlendMat, x3_gXenoActorSourceFile, 1020);
        actor->pBlendMat = 0;
    }
    if (actor->pDynamics != 0) {
        x3_RgHeapFree(actor->pDynamics, x3_gXenoActorSourceFile, 1021);
        actor->pDynamics = 0;
    }
    if (actor->pPartsInfo != 0) {
        x3_RgHeapFree(actor->pPartsInfo, x3_gXenoActorSourceFile, 1022);
        actor->pPartsInfo = 0;
    }
    found = 0;
    for (i = 0; i < x3_XenoActorPoolCount; i++) {
        if (x3_XenoActorActiveTable[i] == actor) {
            x3_XenoActorActiveTable[i] = 0;
            found = 1;
            break;
        }
    }
    if (!found) {
        /* The original passed the text 0x30 bytes after "pAct" in its data, which is "bRelease". */
        x3_assertFailed(x3_gXenoActorExprBReleaseText, x3_gXenoActorSourceFile, 1050);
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
    x3_XenoActorInit(actor);
}

void x3_xglMatrixStackUnit(void);
void x3_xglMatrixStackRotY(float angle);
void x3_xglMatrixStackMulVector(Vector4 *destination, const Vector4 *source);

/* Updates the actor's sweep clip planes (clipPlaneA/B) from sweepPhase and moveState: the range is the model sphere
 * radius (1.0 without a pxy pack), and the eight moveState patterns set the plane angles. */
void x3_XenoActorUpdateClipSweep(XenoActor *actor) {
    float sweepFraction;
    float sweepRange;
    float sweepSpeed;

    if (actor->sweepActive == 0) {
        return;
    }
    sweepSpeed = 0.0f;
    sweepRange = 1.0f;
    actor->clipPlaneScale = sweepRange;
    if (XenoActorModelPack(actor) != 0 && XenoActorModelPack(actor)->magic[0] == 'p' &&
        XenoActorModelPack(actor)->magic[1] == 'x' && XenoActorModelPack(actor)->magic[2] == 'y') {
        sweepRange = XenoActorModelPack(actor)->sphere.w;
        if (sweepSpeed < sweepRange) {
            actor->clipPlaneScale = sweepRange;
        }
    }
    sweepSpeed = actor->sweepSpeed;
    actor->sweepPhase += __builtin_fabsf(sweepSpeed) * 0.033333335f;
    if (sweepSpeed < 0.0f) {
        if (actor->sweepPhase >= 1.0f) {
            actor->sweepPhase = 0.0f;
            actor->sweepActive = 0;
        }
    }
    switch (actor->moveState) {
    case 0:
        if (sweepSpeed < 0.0f) {
            sweepSpeed = actor->sweepPhase * sweepRange - sweepRange * 0.5f;
        } else {
            sweepSpeed = (1.0f - actor->sweepPhase) * sweepRange - sweepRange * 0.5f;
        }
        actor->clipPlaneB.y = actor->rotation.y;
        actor->clipPlaneA.z = sweepSpeed;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.x = 0.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.y = 0.0f;
        x3_xglMatrixStackUnit();
        x3_xglMatrixStackRotY(actor->rotation.y);
        x3_xglMatrixStackMulVector(&actor->clipPlaneA, &actor->clipPlaneA);
        break;
    case 1:
        if (sweepSpeed < 0.0f) {
            sweepSpeed = actor->sweepPhase * sweepRange - sweepRange * 0.5f;
        } else {
            sweepSpeed = (1.0f - actor->sweepPhase) * sweepRange - sweepRange * 0.5f;
        }
        actor->clipPlaneB.y = actor->rotation.y + 3.1415920f;
        actor->clipPlaneA.z = sweepSpeed;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.x = 0.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.y = 0.0f;
        x3_xglMatrixStackUnit();
        x3_xglMatrixStackRotY(actor->rotation.y + 3.1415920f);
        x3_xglMatrixStackMulVector(&actor->clipPlaneA, &actor->clipPlaneA);
        break;
    case 2:
        sweepFraction = (sweepSpeed < 0.0f ? actor->sweepPhase : 1.0f - actor->sweepPhase) * sweepRange * 2.0f;
        actor->clipPlaneB.x = -1.5707960f;
        actor->clipPlaneB.y = 0.0f;
        actor->clipPlaneA.y = sweepFraction;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    case 3:
        sweepFraction = (sweepSpeed < 0.0f ? 1.0f - actor->sweepPhase : actor->sweepPhase) * sweepRange * 2.0f;
        actor->clipPlaneB.x = 1.5707960f;
        actor->clipPlaneB.y = 0.0f;
        actor->clipPlaneA.y = sweepFraction;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    case 4:
        sweepFraction = (sweepSpeed < 0.0f ? actor->sweepPhase : 1.0f - actor->sweepPhase) * sweepRange * 2.0f;
        actor->clipPlaneB.x = -0.7853980f;
        actor->clipPlaneB.y = -1.5707960f;
        actor->clipPlaneA.y = sweepFraction;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    case 5:
        sweepFraction = (sweepSpeed < 0.0f ? 1.0f - actor->sweepPhase : actor->sweepPhase) * sweepRange * 2.0f;
        actor->clipPlaneB.x = 0.7853980f;
        actor->clipPlaneB.y = 1.5707960f;
        actor->clipPlaneA.y = sweepFraction;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    case 6:
        sweepFraction = (sweepSpeed < 0.0f ? actor->sweepPhase : 1.0f - actor->sweepPhase) * sweepRange * 2.0f;
        actor->clipPlaneB.x = -2.3561940f;
        actor->clipPlaneB.y = -1.5707960f;
        actor->clipPlaneA.y = sweepFraction;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    case 7:
        sweepFraction = (sweepSpeed < 0.0f ? 1.0f - actor->sweepPhase : actor->sweepPhase) * sweepRange * 2.0f;
        actor->clipPlaneB.x = 0.7853980f;
        actor->clipPlaneB.y = -1.5707960f;
        actor->clipPlaneA.y = sweepFraction;
        actor->clipPlaneA.w = 1.0f;
        actor->clipPlaneB.z = 0.0f;
        actor->clipPlaneA.x = 0.0f;
        actor->clipPlaneA.z = 0.0f;
        break;
    default: break;
    }
    actor->clipPlaneB.y += actor->rotation.y;
    Vu0AddVectorXYZ(&actor->clipPlaneA, &actor->clipPlaneA, &actor->vector70);
    Vu0AddVectorXYZ(&actor->clipPlaneA, &actor->clipPlaneA, (Vector4 *)actor->localMatrix[3]);
}

/* Sets the distance fade (unmodeled_13c) of a root actor with draw flag 0x4000 from its distance to the active
 * camera: 1.0 inside 20 times unmodeled_010, fading out beyond. */
void x3_XenoActorUpdateShadowFade(XenoActor *actor) {
    XglCamera *camera;
    PxyModelHeader *pack;
    DoublewordAlignedVector4 actorCenter;
    DoublewordVector4 cameraPosition;
    float radius;
    float distance;
    float alpha;

    if (actor->unmodeled_004 != 0) {
        return;
    }
    if ((actor->drawFlags & 0x4000) == 0) {
        return;
    }
    if (actor->parent != 0) {
        return;
    }
    camera = x3_xglStudioSelectGetActiveCamera(0);
    pack = XenoActorModelPack(actor);
    if (pack == 0 || (*(u64 *)pack & 0xFFFFFF) != XENO_PXY_TAG || (pack->flags & 0x81) != 0) {
        return;
    }
    radius = actor->unmodeled_010 * 20.0f;
    actorCenter = actor->position;
    cameraPosition = *(DoublewordVector4 *)&camera->travel.position;
    actorCenter.w = 1.0f;
    distance = x3_xglPointLength(&cameraPosition.vector, &actorCenter);
    if (radius < distance) {
        alpha = 1.0f - zgs_console_div((distance - radius), radius);
        actor->unmodeled_13c = alpha;
        if (actor->unmodeled_13c < 0.0f) {
            actor->unmodeled_13c = 0.0f;
        }
    } else {
        actor->unmodeled_13c = 1.0f;
    }
}

/* Sets the global fade distance scale (XenoActorFadeDistanceScale). */
void x3_XenoActorSetFadeDistanceScale(float scale) {
    x3_XenoActorFadeDistanceScale = scale;
}

/* Fades the actor with its distance to the active camera: alphaScale ramps from 0 at the fade radius to 1 at 1.6 times
 * it (drawFlags bit 0x8000000), or from 1 down to 0 past 25 * XenoActorFadeDistanceScale (bit 0x8000). */
void x3_XenoActorUpdateDistanceFade(XenoActor *actor) {
    XglCamera *camera;
    PxyModelHeader *pack;
    DoublewordAlignedVector4 fadeTarget;
    DoublewordVector4 cameraPosition;
    float radius;
    float distance;
    float fadeEnd;
    float alpha;

    camera = x3_xglStudioSelectGetActiveCamera(0);
    if (camera == 0 || actor->parent != 0) {
        return;
    }
    if (actor->drawFlags & 0x8000000) {
        actor->alphaScale = 1.0f;
        pack = XenoActorModelPack(actor);
        if (pack != 0 && pack->magic[0] == 'p' && pack->magic[1] == 'x' && pack->magic[2] == 'y' &&
            (pack->flags & 0x81) == 0) {
            radius = pack->sphere.w;
            fadeTarget = actor->position;
            cameraPosition = *(DoublewordVector4 *)&camera->travel.position;
            if (actor->fadeRadius != 0.0f) {
                radius = actor->fadeRadius;
            }
            Vu0AddVectorXYZ(&fadeTarget, &fadeTarget, &actor->vector70);
            fadeTarget.w = 1.0f;
            distance = x3_xglPointLength(&cameraPosition.vector, &fadeTarget);
            if (distance < radius) {
                actor->alphaScale = 0.0f;
            } else {
                fadeEnd = radius * 1.6f;
                if (distance < fadeEnd) {
                    actor->alphaScale = 1.0f - zgs_console_div((fadeEnd - distance), (fadeEnd - radius));
                }
            }
            if (actor->alphaScale < 0.0f) {
                actor->alphaScale = 0.0f;
            }
        }
    }
    if (actor->drawFlags & 0x8000) {
        float alphaDistance;

        alpha = 1.0f;
        pack = XenoActorModelPack(actor);
        if (pack == 0 || pack->magic[0] != 'p' || pack->magic[1] != 'x' || pack->magic[2] != 'y' ||
            (pack->flags & 0x81) != 0) {
            actor->alphaScale = alpha;
            return;
        }
        radius = x3_XenoActorFadeDistanceScale * 25.0f;
        cameraPosition.vector = actor->position;
        cameraPosition.vector.w = 1.0f;
        alphaDistance = x3_xglPointLength(&camera->travel.position, &cameraPosition.vector);
        if (radius < alphaDistance) {
            alpha = 1.0f - zgs_console_div((alphaDistance - radius), radius);
            if (alpha < 0.0f) {
                alpha = 0.0f;
            }
        }
        actor->alphaScale = alpha;
    }
}

/* Fades the per-part alpha table (partAlpha) of the stage parts by their distance to the camera. The parts flagged in
 * partFlags are reset to 255 first; a part only lowers its alpha. */
void x3_XenoActorUpdatePartDistanceFade(XenoActor *actor) {
    Vector4 *cameraPosition;
    PxyModelHeader *subPack;
    PxyPart *modelParts;
    PxyPart *modelPart;
    XenoMatrix *matrices;
    XenoMatrix *partMatrix;
    DoublewordVector4 minPoint;
    DoublewordVector4 maxPoint;
    DoublewordVector4 extent;
    Vector4 delta;
    float weight;
    float fade;
    float fullFade;
    float distance;
    float nearDistance;
    float farDistance;
    int i;

    if ((actor->drawFlags & 0x40000000) == 0) {
        return;
    }
    if (actor->partFlags == 0) {
        return;
    }
    cameraPosition = &x3_xglStudioSelectGetActiveCamera(0)->travel.position;
    subPack = (PxyModelHeader *)BYTE_OFFSET(XenoActorModelPack(actor), XenoActorModelPack(actor)->subPackOffset);
    modelParts = (PxyPart *)BYTE_OFFSET(subPack, subPack->partOffset);
    matrices = (XenoMatrix *)BYTE_OFFSET(subPack, subPack->entryMatrixOffset);
    for (i = 0; i < 256; i++) {
        if (actor->partFlags[i] & 1) {
            actor->partAlpha[i] = 255;
        }
    }
    i = 0;
    if (subPack->partCount > 0) {
        fullFade = 1.0f;
        do {
            modelPart = &modelParts[i];
            weight = 1.0f;
            if (modelPart->matrixIndex >= 256 || (actor->partFlags[modelPart->matrixIndex] & 1) == 0) {
                continue;
            }
            if (actor->partWeights != 0) {
                weight = actor->partWeights[modelPart->matrixIndex];
            }
            minPoint = *(DoublewordVector4 *)&modelPart->boundsMin;
            maxPoint = *(DoublewordVector4 *)&modelPart->boundsMax;
            minPoint.vector.x += matrices[modelPart->matrixIndex].m[3][0];
            minPoint.vector.y += matrices[modelPart->matrixIndex].m[3][1];
            minPoint.vector.z += matrices[modelPart->matrixIndex].m[3][2];
            maxPoint.vector.x += matrices[modelPart->matrixIndex].m[3][0];
            maxPoint.vector.y += matrices[modelPart->matrixIndex].m[3][1];
            maxPoint.vector.z += matrices[modelPart->matrixIndex].m[3][2];
            extent.vector.x = __builtin_fabsf(maxPoint.vector.x - minPoint.vector.x);
            extent.vector.z = __builtin_fabsf(maxPoint.vector.z - minPoint.vector.z);
            extent.vector.w = extent.vector.x;
            extent.vector.w = extent.vector.w < extent.vector.z ? extent.vector.z : extent.vector.w;
            fade = 1.0f;
            partMatrix = matrices + modelPart->matrixIndex;
            delta.x = partMatrix->m[3][0] - cameraPosition->x;
            delta.z = partMatrix->m[3][2] - cameraPosition->z;
            distance = __builtin_sqrtf(delta.x * delta.x + delta.z * delta.z);
            nearDistance = weight * extent.vector.w;
            if (distance < nearDistance) {
                fade = 0.0f;
            } else {
                farDistance = weight * 1.5f * extent.vector.w;
                if (distance < farDistance) {
                    fade -= zgs_console_div((farDistance - distance), (farDistance - nearDistance));
                }
            }
            if (fade < 0.0f) {
                fade = 0.0f;
            }
            if (fade < fullFade) {
                unsigned char partAlphaByte = zgs_console_to_uint(fade * 255.0f);

                if (partAlphaByte < actor->partAlpha[modelPart->matrixIndex]) {
                    actor->partAlpha[modelPart->matrixIndex] = partAlphaByte;
                }
            }
        } while (++i < subPack->partCount);
    }
}

/* Stores the stage-part flag table that XenoActorUpdatePartDistanceFade reads. */
void x3_XenoActorSetPartFlags(XenoActor *actor, unsigned char *visibilityFlags) {
    actor->partFlags = visibilityFlags;
}

/* Stores the stage-part weight table that XenoActorUpdatePartDistanceFade reads (null = weight 1.0). */
void x3_XenoActorSetPartWeights(XenoActor *actor, float *partWeights) {
    actor->partWeights = partWeights;
}

void x3_xenoActorApplyXstVisuals(XenoActor *actor);

/* Re-attaches the actor to its parent at the joint of the last motion key whose frame has been reached (keys of
 * format 1.6 and up), then runs xenoActorApplyXstVisuals and XenoActorApplyClusterEntry. */
void x3_XenoActorUpdateJointAttach(XenoActor *actor) {
    TiOffsetEntry *motionEntry;
    XenoActor *parent;
    XenoJointKeyTable *keyTable;
    int jointId;
    int i;
    int *idPtr;
    float *framePtr;

    if (actor != 0) {
        if (actor->pLocalMat != 0 && (motionEntry = actor->motionKeys[0]) != 0 && 1.6f <= motionEntry->version &&
            motionEntry->tables.second.flags != 0 && (parent = actor->parent) != 0) {
            keyTable = (XenoJointKeyTable *)BYTE_OFFSET(motionEntry, motionEntry->keyTableOffset);
            framePtr = &keyTable->keys[0].frame;
            idPtr = &keyTable->keys[0].jointId;
            if (keyTable->count != 0) {
                jointId = *idPtr;
                i = 0;
                if (keyTable->count > 0 && *framePtr <= actor->frame) {
                /* kept: the goto loop is the original's key scan; a for loop changes the emitted order */
                top:
                    jointId = *idPtr;
                    i++;
                    framePtr = (float *)idPtr + 1;
                    idPtr += 2;
                    if (i < keyTable->count && *framePtr <= actor->frame) {
                        goto top;
                    }
                }
                x3_XenoActorReleaseChild(parent, actor);
                x3_XenoActorAttachChildToJoint(parent, actor, jointId);
            }
        }
        x3_xenoActorApplyXstVisuals(actor);
        x3_XenoActorApplyClusterEntry(actor);
    }
}

/* Clears resetFlags bits 0x20000 and 0x40000. */
void x3_XenoActorClearResetBits(XenoActor *actor) {
    actor->resetFlags &= 0xFFFDFFFF;
    actor->resetFlags &= 0xFFFBFFFF;
}

typedef struct XenoKey {
    float frame;
    int value;
} XenoKey;

typedef struct XenoKeyList {
    int count;
    XenoKey keys[1];
} XenoKeyList;

/* For the key tables flagged 2 and 4 of a version 1.6+ offset entry, sets resetFlags 0x20000 (table 2) or 0x40000
 * (table 4) when a key of that table lies in [frame, frame + speed) of state A. The tables follow one another; flag 1
 * skips the first. */
void x3_XenoActorUpdateResetKeyHits(XenoActor *actor) {
    TiOffsetEntry *motionEntry;
    XenoKeyList *keyList;
    float *frameCursor;
    int *valueCursor;
    int hitValue;
    int i;
    int keyCountA;
    int keyCountB;

    motionEntry = actor->motionKeys[0];
    if (motionEntry == 0) {
        return;
    }
    if (motionEntry->version < 1.6f) {
        return;
    }
    if ((motionEntry->tables.second.flags & (2 | 4)) == 0) {
        /* Neither table is read, and the word at keyTableOffset is no offset in such an entry. */
        return;
    }
    hitValue = 0;
    keyList = (XenoKeyList *)BYTE_OFFSET(motionEntry, motionEntry->keyTableOffset);
    frameCursor = &keyList->keys[0].frame;
    valueCursor = &keyList->keys[0].value;
    if (motionEntry->tables.second.flags & 1) {
        keyList = (XenoKeyList *)&keyList->keys[keyList->count];
        frameCursor = &keyList->keys[0].frame;
        valueCursor = &keyList->keys[0].value;
    }
    if (motionEntry->tables.second.flags & 2) {
        keyCountA = keyList->count;
        for (i = 0; i < keyCountA; i++) {
            if (actor->frame <= *frameCursor && *frameCursor < actor->frame + XenoActorStateA(actor)->speed) {
                hitValue = *valueCursor;
                break;
            }
            frameCursor = (float *)(valueCursor + 1);
            valueCursor += 2;
        }
        if (hitValue != 0) {
            actor->resetFlags |= 0x20000;
        }
        keyList = (XenoKeyList *)&keyList->keys[keyList->count];
        frameCursor = &keyList->keys[0].frame;
        valueCursor = &keyList->keys[0].value;
    }
    if (actor->motionKeys[0]->tables.second.flags & 4) {
        hitValue = 0;
        keyCountB = keyList->count;
        for (i = 0; i < keyCountB; i++) {
            if (actor->frame <= *frameCursor && *frameCursor < actor->frame + XenoActorStateA(actor)->speed) {
                hitValue = *valueCursor;
                break;
            }
            frameCursor = (float *)(valueCursor + 1);
            valueCursor += 2;
        }
        if (hitValue != 0) {
            actor->resetFlags |= 0x40000;
        }
        keyList = (XenoKeyList *)&keyList->keys[keyList->count];
        frameCursor = &keyList->keys[0].frame;
        valueCursor = &keyList->keys[0].value;
    }
}

void x3_xglMatrixStackTrans(const Vector4 *vector);
void x3_xglMatrixStackRotX(float angle);
void x3_xglMatrixStackRotZ(float angle);
void x3_xglMatrixStackScale(const Vector4 *vector);
void x3_xglMatrixStackSave(Matrix4 matrix);
void x3_xglMatrixInverse(Matrix4 *out, Matrix4 *in);
void x3_xglVectorMulMat(Vector4 *dst, Matrix4 matrix, Vector4 *src);
void x3_xglCurSetRotateZ(float angle);
void x3_xglVectorAddXYZ(Vector4 *out, Vector4 *first, Vector4 *second);
void x3_tiMRPackageAdvanceAnim(TiMRPackage *package);
void x3_tiMRPackageAdvanceAnimUnwrapped(TiMRPackage *package);
void x3_tiMRPackageAdvanceFaceAnim(TiMRPackage *package);
void x3_tiMRPackageAdvanceFaceAnimUnwrapped(TiMRPackage *package);
void x3_XenoActorUpdateShadowFade(XenoActor *actor);
void x3_XenoActorShiftJoints(XenoActor *actor, int shiftDirection, int moveX, int moveY, int moveZ);

/* Advances the actor one frame: rebuilds its matrix stack, updates the joint rest rows and the root vector (vector70)
 * from the joint matrices, steps the motion of packages A and B, runs the sweep, fade and part-fade updates and
 * recurses into the children. */
void x3_XenoActorUpdateTree(XenoActor *actor) {
    Matrix4 stackMatrix;
    Matrix4 inverseMatrix;
    Vector4 posDelta;
    Vector4 angleDelta;
    Vector4 angles;
    Vector4 jointDelta;
    float fpOne;
    Vector4 *localPosition;
    float fpZero;
    unsigned char *subPack;
    XenoRsrcHeader *resourceHeader;
    int isActive;
    int hasSolver;
    XenoHrc *hrc;
    unsigned int i;
    Vector4 *previousPosition;
    Vector4 *position;
    XenoActor *child;
    XenoActor **childSlot;
    int remaining;
    /* PORT: the advance of the clocks, for the poses between two logic frames. */
    int advancedA = 0, advancedB = 0;
    float beforeA, beforeB;

    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 1684);
    }
    hasSolver = 0;
    isActive = 1;
    actor->drawFlags &= 0xFDFFFFFF;
    resourceHeader = (XenoRsrcHeader *)actor->rsrc[XAct_Rsrc_MDL];
    x3_XenoActorClearResetBits(actor);
    if (resourceHeader != 0) {
        subPack = BYTE_OFFSET(resourceHeader, resourceHeader->subPackOffset);
        hasSolver = *(int *)(subPack + 0xF8) != 0;
    }
    actor->animTime += actor->unmodeled_0ac;
    if (actor->pLocalMat == 0 || (actor->resetFlags & 0x2000)) {
        isActive = 0;
    } else if (actor->resetFlags & 0x8000) {
        if (actor->resetFlags & 0x10000) {
            isActive = 0;
        }
    }

    if (isActive) {
        x3_XenoActorPushMatrix(actor);
        hrc = actor->pHrcData;
        if (hrc->jointRecordCount != 0) {
            if (actor->resetFlags & 0x1000) {
                XenoActorStateA(actor)->motionFlags |= 0x100;
            } else {
                XenoActorStateA(actor)->motionFlags &= ~0x100;
            }
            actor->resetFlags &= ~0x1000;
            position = &actor->position;
            previousPosition = &actor->previousPosition;
            x3_xglMatrixStackUnit();
            x3_xglMatrixStackTrans(position);
            x3_xglMatrixStackRotZ(actor->rotation.z);
            x3_xglMatrixStackRotY(actor->rotation.y);
            x3_xglMatrixStackRotX(actor->rotation.x);
            x3_xglMatrixStackScale(&actor->scale);
            x3_xglMatrixStackSave(stackMatrix);
            x3_xglMatrixInverse(&inverseMatrix, &stackMatrix);
            x3_xglVectorMulMat(&posDelta, inverseMatrix, previousPosition);
            posDelta.x *= 0.15f;
            posDelta.y *= 0.15f;
            posDelta.z *= 0.15f;
            QuadwordCopy(&angles, &actor->rotation);
            while (angles.x < 0.0f) {
                angles.x = angles.x + 6.2831855f;
            }
            while (angles.y < 0.0f) {
                angles.y = angles.y + 6.2831855f;
            }
            while (angles.z < 0.0f) {
                angles.z = angles.z + 6.2831855f;
            }
            if ((actor->resetFlags & 0x800) == 0) {
                angleDelta.x = actor->angle[0] - angles.x;
                angleDelta.y = actor->angle[1] - angles.y;
                angleDelta.z = actor->angle[2] - angles.z;
                x3_xglCurSetRotateZ(angleDelta.z);
                x3_xglCurMulRotateY(angleDelta.y);
                x3_xglCurMulRotateX(angleDelta.x);
                for (i = 0; i < actor->pHrcData->jointRecordCount; i++) {
                    x3_xglVectorAddXYZ((Vector4 *)actor->jointRecords[i].rest, (Vector4 *)actor->jointRecords[i].rest,
                                       &posDelta);
                    x3_xglCurApplyVector(&jointDelta, &actor->jointRecords[i].translation.vector);
                    jointDelta.x = (jointDelta.x - actor->jointRecords[i].translation.vector.x) * 0.3f;
                    jointDelta.y = (jointDelta.y - actor->jointRecords[i].translation.vector.y) * 0.3f;
                    jointDelta.z = (jointDelta.z - actor->jointRecords[i].translation.vector.z) * 0.3f;
                    Vu0AddVector(actor->jointRecords[i].rest, actor->jointRecords[i].rest, &jointDelta);
                }
            }
            QuadwordCopy(&actor->previousPosition, &actor->position);
            QuadwordCopy(actor->angle, &angles);
            actor->resetFlags &= ~0x800;
        }
        if (actor->resetFlags & 0x200) {
            x3_XenoActorResetChannelFlags(actor);
            actor->resetFlags &= ~0x200;
        }
        x3_tiMRStateSetPosition(XenoActorStateA(actor), actor->frame);
        x3_tiMRStateSetPosition(XenoActorStateB(actor), actor->selectorRangeMin);
        x3_XenoActorApplyRequestedMode(actor);
        if (actor->resetFlags & 0x400) {
            x3_XenoActorShiftJoints(actor, 1, 1, 1, 1);
            actor->resetFlags &= ~0x400;
        }
        actor->vector70.x = actor->jointMatrices[1].m[3][0];
        actor->vector70.y = actor->jointMatrices[1].m[3][1];
        actor->vector70.z = actor->jointMatrices[1].m[3][2];
        actor->vector70.w = 1.0f;
        x3_XenoActorUpdateResetKeyHits(actor);
    } else {
        if (hasSolver && !(actor->resetFlags & 0x2000)) {
            x3_tiMRStateSetPosition(XenoActorStateA(actor), actor->frame);
            x3_tiMRStateSetPosition(XenoActorStateB(actor), actor->selectorRangeMin);
            x3_XenoActorApplyRequestedMode(actor);
            actor->resetFlags &= ~0x200;
            /* kept: fpZero and fpOne are loaded before the stores (decides the emitted order) */
            fpZero = 0.0f;
            fpOne = 1.0f;
            actor->vector70.z = fpZero;
            actor->vector70.y = fpZero;
            actor->vector70.x = fpZero;
            actor->vector70.w = fpOne;
        } else if (actor->jointMatrices != 0 && actor->pLocalMat != 0 && !(actor->resetFlags & 0x200)) {
            actor->vector70.x = actor->jointMatrices[1].m[3][0];
            actor->vector70.y = actor->jointMatrices[1].m[3][1];
            actor->vector70.z = actor->jointMatrices[1].m[3][2];
            actor->vector70.w = 1.0f;
        } else {
            /* kept: fpZero and fpOne are loaded before the stores (decides the emitted order) */
            fpZero = 0.0f;
            fpOne = 1.0f;
            actor->vector70.z = fpZero;
            actor->vector70.y = fpZero;
            actor->vector70.x = fpZero;
            actor->vector70.w = fpOne;
        }
    }

    actor->localPosition = actor->position;
    beforeA = ((XenoMotionState *)XenoActorStateA(actor))->frame;
    beforeB = ((XenoMotionState *)XenoActorStateB(actor))->frame;
    if ((((actor->pHrcData && (actor->motionKeys[0] || actor->motionKeys[1])) || hasSolver) ||
         (actor->motionXstData != 0)) &&
        !(actor->resetFlags & 0x2000)) {
        ((DoublewordVector4 *)&actor->localPosition)->words[0] = ((DoublewordVector4 *)&actor->vector70)->words[0];
        ((DoublewordVector4 *)&actor->localPosition)->words[1] = ((DoublewordVector4 *)&actor->vector70)->words[1];
        actor->localPosition.y = 0.0f;
        localPosition = &actor->localPosition;
        x3_xglVectorScaleXYZ(&angleDelta, localPosition, zgs_console_div(1.0f, actor->scale.x));
        angleDelta.w = 1.0f;
        x3_xglVectorMulMat(localPosition, actor->localMatrix, &angleDelta);
        QuadwordCopy(&angleDelta, localPosition);
        ((DoublewordVector4 *)localPosition)->words[0] = ((DoublewordVector4 *)&angleDelta)->words[0];
        ((DoublewordVector4 *)&actor->localPosition)->words[1] = ((DoublewordVector4 *)&angleDelta)->words[1];
        if ((actor->resetFlags & 1) == 0) {
            advancedA = 1;
            if (actor->resetFlags & 2) {
                x3_tiMRPackageAdvanceAnimUnwrapped((TiMRPackage *)XenoActorPackageB(actor));
            } else {
                x3_tiMRPackageAdvanceAnim((TiMRPackage *)XenoActorPackageB(actor));
            }
            actor->frame = ((XenoMotionState *)XenoActorStateA(actor))->frame;
        }
    }
    if (actor->pHrcData && ((actor->motionKeys[2] || actor->motionKeys[3])) && !(actor->resetFlags & 0x2000)) {
        if (!(actor->resetFlags & 4)) {
            advancedB = 1;
            if (actor->resetFlags & 8) {
                x3_tiMRPackageAdvanceFaceAnimUnwrapped((TiMRPackage *)XenoActorPackageB(actor));
            } else {
                x3_tiMRPackageAdvanceFaceAnim((TiMRPackage *)XenoActorPackageB(actor));
            }
            actor->selectorRangeMin = ((XenoMotionState *)XenoActorStateB(actor))->frame;
        }
    }
    xenoPoseAdvanced(actor, advancedA, beforeA, advancedB, beforeB);

    x3_XenoActorUpdateClipSweep(actor);
    x3_XenoActorUpdateDistanceFade(actor);
    x3_XenoActorUpdateShadowFade(actor);
    x3_XenoActorUpdatePartDistanceFade(actor);
    childSlot = actor->children;
    remaining = 7;
    do {
        child = *childSlot;
        childSlot++;
        if (child != 0) {
            x3_XenoActorUpdateTree(child);
        }
        remaining--;
    } while (remaining >= 0);
}

/* One 0x30-byte item of the HRC table: a radius word and the ring data drawn with it. */
typedef struct XenoHrcItem {
    unsigned char unk_00[4];
    float radius;
    unsigned char unk_08[0x18];
    unsigned char ring[0x10];
} XenoHrcItem;

/* Draws each item of the HRC table at actor+0x630 (0x30 bytes each, from its dataOffset) at the item's weight through
 * tiDrawCollisionDrawObjectRing. */
void x3_XenoActorDrawCollisionRings(XenoActor *actor) {
    XenoHrc *hrcData;
    unsigned int hrcItemIndex;
    XenoHrcItem *hrcItem;

    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 0x77D);
    }
    hrcData = actor->pHrcData;
    hrcItemIndex = 0;
    if (hrcData != 0) {
        hrcItem = (XenoHrcItem *)BYTE_OFFSET(hrcData, hrcData->dataOffset);
        if (hrcData->count != 0) {
            do {
                /* The ring is drawn at the item's point (+0x20) in the colour of x3_xenoActorHrcItemLabel, at the
                 * item's radius as its scale. */
                x3_tiDrawCollisionDrawObjectRing((const Vector4 *)hrcItem->ring,
                                                 (const unsigned int *)x3_xenoActorHrcItemLabel, hrcItem->radius);
                hrcItemIndex++;
                hrcItem++;
            } while (hrcItemIndex < actor->pHrcData->count);
        }
    }
}

int x3_tiMRPackageGetNodeMatrix(TiMRPackage *pMRPack, u32 key, Matrix4 nodeMatrix, int useGlobalMatrix);
void x3_xglMatrixMul(XenoMatrix *dst, XenoMatrix *a, XenoMatrix *b);

/* Fills matrix with the matrix of the node named nodeKey (tiMRPackageGetNodeMatrix, which takes the caller's own
 * arguments) and multiplies it by the override matrix, or by the local matrix when none is set. Returns 0 and leaves
 * matrix alone when the node is not found. */
int x3_XenoActorMulMatrix(XenoActor *actor, u32 nodeKey, XenoMatrix *matrix, int useGlobalMatrix) {
    if (x3_tiMRPackageGetNodeMatrix(&actor->motionPack, nodeKey, matrix->m, useGlobalMatrix) == 0) {
        return 0;
    }
    if (actor->overrideMatrix != 0) {
        x3_xglMatrixMul(matrix, matrix, actor->overrideMatrix);
    } else {
        x3_xglMatrixMul(matrix, matrix, XenoActorLocalMatrix(actor));
    }
    return 1;
}

int x3_tiMRPackageGetNodePoint(TiMRPackage *pMRPack, u32 key, Vector4 *nodePoint, int useGlobalMatrix);

/* Fills vector with the point of the node named nodeKey (tiMRPackageGetNodePoint, which takes the caller's own
 * arguments) and transforms it by the override matrix, or by the local matrix when none is set. Returns 0 and leaves
 * vector alone when the node is not found. */
int x3_XenoActorMulVector(XenoActor *actor, u32 nodeKey, Vector4 *vector, int useGlobalMatrix) {
    if (x3_tiMRPackageGetNodePoint(&actor->motionPack, nodeKey, vector, useGlobalMatrix) == 0) {
        return 0;
    }
    if (actor->overrideMatrix != 0) {
        x3_xglVectorMulMat(vector, actor->overrideMatrix, vector);
    } else {
        x3_xglVectorMulMat(vector, actor->localMatrix, vector);
    }
    return 1;
}

void x3_xglMatrixStackLoad(Matrix4 matrix);
void x3_xglMatrixStackMul(Matrix4 matrix);

/* Builds the actor transform on the matrix stack from its parent (or from itself), saves it in localMatrix and
 * concatenates the override matrix; a slot of 2 or more also multiplies by the parent's joint matrix and the pack's
 * joint matrix. */
void x3_XenoActorPushMatrix(XenoActor *actor) {
    XenoActor *transformOrigin;
    PxyModelHeader *pack;

    transformOrigin = actor->parent;
    x3_xglMatrixStackUnit();
    if (transformOrigin == 0) {
        transformOrigin = actor;
    }
    x3_xglMatrixStackTrans(&transformOrigin->position);
    x3_xglMatrixStackRotZ(transformOrigin->rotation.z);
    x3_xglMatrixStackRotY(transformOrigin->rotation.y);
    x3_xglMatrixStackRotX(transformOrigin->rotation.x);
    x3_xglMatrixStackScale(&transformOrigin->scale);
    x3_xglMatrixStackTrans(&transformOrigin->vector60);
    x3_xglMatrixStackSave(actor->localMatrix);
    if (actor->overrideMatrix != 0) {
        x3_xglMatrixMul(XenoActorLocalMatrix(actor), XenoActorLocalMatrix(actor), actor->overrideMatrix);
    }
    if (XenoActorSlotIndex(actor) >= 2 && actor->parent != 0 && actor->parent->jointMatrices != 0) {
        pack = XenoActorModelPack(actor->parent);
        x3_xglMatrixStackLoad(actor->localMatrix);
        x3_xglMatrixStackMul(actor->parent->jointMatrices[XenoActorSlotIndex(actor)].m);
        x3_xglMatrixStackMul(
            ((XenoMatrix *)(BYTE_OFFSET(pack, pack->jointMatrixOffset)))[XenoActorSlotIndex(actor) - 2].m);
        x3_xglMatrixStackSave(actor->localMatrix);
    }
}

void x3_tiMRPackageSetSolverPassCount(TiMRPackage *pMRPackage, int value);

/* Sets the first word of package B (shadowB) of the actor. */
void x3_XenoActorSetSolverPasses(XenoActor *actor, int value) {
    x3_tiMRPackageSetSolverPassCount(XenoActorPackageB(actor), value);
}

void x3_tiMRPackageSetVectorUniform(TiMRPackage *pMRPackage, float value);

/* Sets the uniform scale of package B (shadowB) of the actor to value. */
void x3_XenoActorSetVectorUniform(XenoActor *actor, float value) {
    x3_tiMRPackageSetVectorUniform(XenoActorPackageB(actor), value);
}

void x3_tiMRPackageSetVector(TiMRPackage *pMRPackage, float x, float y, float z);

/* Sets the scale vector of package B (shadowB) of the actor. */
void x3_XenoActorSetVector(XenoActor *actor, float x, float y, float z) {
    x3_tiMRPackageSetVector(XenoActorPackageB(actor), x, y, z);
}

void x3_pxySetClipPlaneWithAngle(Vector4 *plane, Vector4 *angle, Vector4 *rotation);
void x3_pxyAddClipPlanePair(Vector4 *plane, Vector4 *angle);
void x3_pxySetBreakup(Vector4 *plane, Vector4 *angle, int maskedPlaneCount, float x, float y, float z, u32 *planeMask);
void x3_xenoActorLightBindActor(XenoActor *actor, const Vector4 *position);
void x3_tiDrawJointDrawActor(XenoActor *actor, XenoMatrix *joints, XenoMatrix *localMatrix);
void x3_pxySetShadowMode(int mode, float a, float b, float c);
void x3_pxySetTrackCallerValues(float x, float y);
void x3_pxySetPlaneParams(float a, float b);
void x3_pxySetJointMatrices(Matrix *joints, Matrix *globalMatrices);
void x3_pxySetMotionGlobalMatrices(Matrix *motionMatrices);
void x3_pxyStateSetDirty(void);
void x3_pxyForceCameraVisibleSet(void);
void x3_nmlModelSetFogDist(float fogNear, float fogFar, float fogMin, float fogMax);
void x3_nmlModelSetFogCol(void *color);
void x3_nmlModelSetLight(XglLightSet *light);
void x3_nmlModelSetScale(const Vector4 *scale);
void x3_nmlModelSetSortOffset(float value);
void x3_nmlModelSetHideMask(void *visibility);
void x3_nmlModelSetTransparency(float value);
void x3_nmlModelSetStencil(int value);
void x3_nmlModelSetZwrite(int value);
void x3_nmlModelSetFlagBit40(void);
void x3_nmlModelSetFlagBit80000(void);
void x3_nmlModelSetFlagBit200000(void);
void x3_nmlModelSetDrawMatrix(float matrix[4][4]);
void x3_nmlModelSetTexture(void *texture);
void x3_nmlModelSetPartStrengths(void *mode);
void *x3_xglPacketReserve(int size);
void x3_pxySetModelPosition(Vector4 *position);
void x3_pxySetAnimTime(float value);
void x3_pxyAddRenderLevel(int level);
int x3_pxySubmitModel(PxyModelHeader *pack);
void x3_pxySetReceiverPartList(unsigned char *block);
void x3_pxySetParentModel(void *light);
void x3_pxyAbortModel(void);
void x3_pxyEnableRenderFlag10000(void);
void x3_pxyEnableRenderFlag20000(void);
void x3_pxyEnableRenderFlag40000(void);
void x3_pxyHideModel(void);
int x3_pxyIsModelHidden(void);
void x3_pxyStateSetFlag3E4Bit3(void);
void x3_pxySetStateFlag4(void);
void x3_pxyRenderStatusSetBit10(void);
void x3_tiMotionUpdateVisibility(TiMRPackage *pMRPack, unsigned char *pVisible);

/*
 * PORT: the actors as the draws of the last logic frame found them. A draw run between two logic
 * frames (x3_StepDrawRun) draws each actor from the copy that the logic frame's draw of it kept,
 * in the order of the logic frame's draws, and then gives the actor back what the logic frame
 * left: what a draw takes once (a skip, a held focus, the stencil planes) is taken again, and what
 * the logic frame changed after the draw does not show before the next one. The copies are kept
 * while frames can be shorter than a logic frame, and emptied when the actors of the next logic
 * frame are drawn (x3_XenoActorDisp).
 *
 * The form of an actor is shown at the part of the logic frame that the picture reaches
 * (x3_StepShown). The logic frame's draw keeps the actor's matrix that it drew with and the place
 * of its root. A picture at r below 1 shows the actor's matrix on its way from the one of the logic
 * frame before to the logic frame's (the place and the size along a line, the turn along the
 * shorter arc between the two turns), and the pose of its joints that the animation library
 * produces again for r (xenoPoseSolve above): the matrices of that pose replace the logic frame's
 * for the draw, and the root takes its place from them. At r 1 the form is the logic frame's own.
 * An actor is shown at once in its new form when the logic frame before did not draw it with the
 * same model and the same count of matrices, when the frames before were whole logic frames, or
 * when its move is far larger than its move in the logic frame before (twice it and a small step
 * more), as an actor that is set down elsewhere.
 */
#define XENO_TICK_DRAW_COPIES 256
static XenoActor xenoTickDrawCopies[XENO_TICK_DRAW_COPIES];
static XenoActor *xenoTickDrawActors[XENO_TICK_DRAW_COPIES];
static int xenoTickDrawCount;
static int xenoTickDrawCursor;
static uint64_t xenoTickDrawLogic = ~(uint64_t)0;
/* PORT: per-logic-frame fog suppression flag (e.g. Erde Kaiser summon), replayed on draw runs. */
static int xenoTickSuppressFog;

#define XENO_STEP_MATRICES 16384
#define XENO_STEP_PLACE 8.0f

typedef struct XenoStepForm {
    const void *pack;
    const XenoActor *parent;
    const void *overrideMatrix;
    short attachSlotIndex;
    XenoMatrix local;
    Vector4 root;
    Vector4 position;
    Vector4 rotation;
    float groundHeight;
    int joints;
    /* The same actor's form in the logic frame before, or -1 when it is shown at once. */
    int before;
    float move;
    /* What the actor held before its form at r was put in, given back after the draw. */
    XenoMatrix *logicJoints;
    XenoMatrix *shownJoints;
    float logicShadowHeight;
    int shown;
    int skipped;
    int snapped;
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

    return zgs_console_sqrt(dx * dx + dy * dy + dz * dz);
}

/* Keeps the form of an actor that the logic frame draws; the copy of the actor has index index. */
static void xenoStepKeep(XenoActor *actor, int index) {
    XenoStepForm *form = &xenoStepForms[xenoStepBank][index];
    const int other = xenoStepBank ^ 1;
    int i, j;

    xenoStepActors[xenoStepBank][index] = actor;
    xenoStepCount[xenoStepBank] = index + 1;
    form->pack = XenoActorModelPack(actor);
    form->parent = actor->parent;
    form->overrideMatrix = actor->overrideMatrix;
    form->attachSlotIndex = actor->attachSlotIndex;
    memcpy(form->local.m, actor->localMatrix, sizeof(form->local.m));
    form->root = actor->vector70;
    form->position = actor->position;
    form->rotation = actor->rotation;
    form->groundHeight = actor->collision[0].distance;
    form->joints = 0;
    form->before = -1;
    form->move = 0.0f;
    form->shownJoints = 0;
    form->shown = 0;
    form->skipped = 1;
    form->snapped = 0;
    if (actor->pHrcData != 0 && actor->jointMatrices != 0) {
        form->joints = (int)actor->pHrcData->numTransform;
    }
    if ((actor->drawFlags & 0x6) != 0) {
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

        if (old->pack == form->pack && old->joints == form->joints && old->parent == form->parent &&
            old->attachSlotIndex == form->attachSlotIndex && old->overrideMatrix == form->overrideMatrix) {
            /* Paired for now; the move decides once the draw has made the actor's matrix. */
            form->before = j;
        }
    }
}

/* The form whose draw is under way, and whether the draw is the logic frame's. The draw makes the
 * actor's matrix first (x3_XenoActorPushMatrix); xenoStepAfterPush then keeps it (the logic
 * frame's draw) and puts the form at r in. */
static XenoStepForm *xenoStepDrawing;
static int xenoStepDrawingTick;
static XenoActor *xenoStepShownActor;

static void xenoStepShow(XenoActor *actor, XenoStepForm *form, float r);
static int xenoStepHasPlace(const XenoActor *actor);
static int xenoStepMatrixSnapped(const float a[4][4], const float b[4][4]);

static const XenoStepForm *xenoStepCurrentForm(const XenoActor *actor) {
    int i;

    for (i = xenoStepCount[xenoStepBank] - 1; i >= 0; i--) {
        if (xenoStepActors[xenoStepBank][i] == actor) {
            return &xenoStepForms[xenoStepBank][i];
        }
    }
    return 0;
}

static XenoStepForm *xenoStepLastTickForm;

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
        form->snapped = 0;
        memcpy(form->local.m, actor->localMatrix, sizeof(form->local.m));
        if (form->before >= 0) {
            int cut = xenoPoseWasCut(actor, xenoTickDrawLogic);

            if (!cut && actor->parent != 0) {
                const XenoActor *p;

                for (p = actor->parent; p != 0; p = p->parent) {
                    const XenoStepForm *parentForm = xenoStepCurrentForm(p);

                    if (xenoPoseWasCut(p, xenoTickDrawLogic) || xenoStepHasPlace(p) ||
                        (parentForm != 0 && (parentForm->before < 0 || parentForm->skipped || parentForm->snapped))) {
                        cut = 1;
                        break;
                    }
                }
            }
            if (cut) {
                form->before = -1;
            } else {
                const XenoStepForm *old = &xenoStepForms[xenoStepBank ^ 1][form->before];
                const float last = old->before >= 0 ? old->move : 0.0f;
                const float localMove = xenoStepDistance(form->local.m[3], old->local.m[3]);
                const float formRoot[4] = {form->root.x, form->root.y, form->root.z, form->root.w};
                const float oldRoot[4] = {old->root.x, old->root.y, old->root.z, old->root.w};
                const float rootMove = xenoStepDistance(formRoot, oldRoot);

                form->move = localMove > rootMove ? localMove : rootMove;
                if (!(form->move <= 2.0f * last + XENO_STEP_PLACE)) {
                    form->before = -1;
                } else {
                    form->snapped = xenoStepMatrixSnapped(old->local.m, form->local.m);
                }
            }
        }
    }
    xenoStepShow(actor, form, x3_StepShown);
}

/* PORT: places and turns that the pictures show for actors that take their own step on the pieces
 * (x3_XenoActorStepPlace), until the actors of the picture are drawn. */
#define XENO_STEP_PLACES 16
static XenoActor *xenoStepPlaceActors[XENO_STEP_PLACES];
static Vector4 xenoStepPlacePositions[XENO_STEP_PLACES], xenoStepPlaceRotations[XENO_STEP_PLACES];
static int xenoStepPlaceCount;

static int xenoStepHasPlace(const XenoActor *actor) {
    int i;

    for (i = 0; i < xenoStepPlaceCount; i++) {
        if (xenoStepPlaceActors[i] == actor) {
            return 1;
        }
    }
    return 0;
}

/* Clears all kept sub-frame pose and draw-step state when the actor pool is re-initialized. */
static void xenoStepPoolReset(void) {
    xenoStepCount[0] = 0;
    xenoStepCount[1] = 0;
    xenoTickDrawCount = 0;
    xenoTickDrawCursor = 0;
    xenoTickDrawLogic = ~(uint64_t)0;
    xenoTickSuppressFog = 0;
    xenoPoseRecordCount = 0;
    xenoPoseArenaUsed = 0;
    xenoPoseArenaLogic = ~(uint64_t)0;
    xenoStepPlaceCount = 0;
    xenoStepShownCount = 0;
    xenoStepShownActor = 0;
    xenoStepDrawing = 0;
    xenoStepDrawingTick = 0;
    xenoPartsResetAll();
}

void x3_XenoActorStepPlace(XenoActor *actor, const Vector4 *position, const Vector4 *rotation) {
    int i;

    if (actor == 0) {
        return;
    }
    for (i = 0; i < xenoStepPlaceCount; i++) {
        if (xenoStepPlaceActors[i] == actor) {
            xenoStepPlacePositions[i] = *position;
            xenoStepPlaceRotations[i] = *rotation;
            return;
        }
    }
    if (xenoStepPlaceCount >= XENO_STEP_PLACES) {
        return;
    }
    xenoStepPlaceActors[xenoStepPlaceCount] = actor;
    xenoStepPlacePositions[xenoStepPlaceCount] = *position;
    xenoStepPlaceRotations[xenoStepPlaceCount] = *rotation;
    xenoStepPlaceCount++;
}

void x3_XenoActorStepShowPosition(const XenoActor *actor, float r, Vector4 *out) {
    int i;

    if (out == 0) {
        return;
    }
    if (actor == 0) {
        memset(out, 0, sizeof(*out));
        return;
    }
    if (r >= 1.0f) {
        *out = actor->position;
        return;
    }
    for (i = 0; i < xenoStepPlaceCount; i++) {
        if (xenoStepPlaceActors[i] == actor) {
            *out = xenoStepPlacePositions[i];
            return;
        }
    }
    if (xenoTickDrawLogic == x3_xglStepPictureLogicFrame()) {
        const int other = xenoStepBank ^ 1;

        for (i = 0; i < xenoStepCount[xenoStepBank]; i++) {
            if (xenoStepActors[xenoStepBank][i] == actor && !xenoStepForms[xenoStepBank][i].skipped) {
                const XenoStepForm *form = &xenoStepForms[xenoStepBank][i];

                if (form->before >= 0 && form->before < xenoStepCount[other]) {
                    const XenoStepForm *old = &xenoStepForms[other][form->before];

                    out->x = old->position.x + (form->position.x - old->position.x) * r;
                    out->y = old->position.y + (form->position.y - old->position.y) * r;
                    out->z = old->position.z + (form->position.z - old->position.z) * r;
                    out->w = form->position.w;
                    return;
                }
                break;
            }
        }
    }
    *out = actor->position;
}

/* The actor's matrix made by the draw from the place and turn that the picture shows for it, when
 * it takes its own step. Returns 0 when it does not. */
static int xenoStepPlaced(XenoActor *actor) {
    int i;

    for (i = 0; i < xenoStepPlaceCount; i++) {
        if (xenoStepPlaceActors[i] == actor) {
            const Vector4 position = actor->position, rotation = actor->rotation;

            actor->position = xenoStepPlacePositions[i];
            actor->rotation = xenoStepPlaceRotations[i];
            x3_XenoActorPushMatrix(actor);
            actor->position = position;
            actor->rotation = rotation;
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
    memcpy(actor->localMatrix, form->local.m, sizeof(actor->localMatrix));
    actor->vector70 = form->root;
    actor->jointMatrices = form->logicJoints;
    actor->unmodeled_124 = form->logicShadowHeight;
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
        scale[i] = zgs_console_sqrt(m[i][0] * m[i][0] + m[i][1] * m[i][1] + m[i][2] * m[i][2]);
        if (!(scale[i] > 1.0e-6f)) {
            return -1;
        }
        for (j = 0; j < 3; j++) {
            r[i][j] = zgs_console_div(m[i][j], scale[i]);
        }
    }
    det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
          r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (!(det > 0.0f)) {
        return 0;
    }
    trace = r[0][0] + r[1][1] + r[2][2];
    if (trace > 0.0f) {
        s = zgs_console_sqrt(trace + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = zgs_console_div(r[1][2] - r[2][1], s);
        q[1] = zgs_console_div(r[2][0] - r[0][2], s);
        q[2] = zgs_console_div(r[0][1] - r[1][0], s);
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        s = zgs_console_sqrt(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2.0f;
        q[3] = zgs_console_div(r[1][2] - r[2][1], s);
        q[0] = 0.25f * s;
        q[1] = zgs_console_div(r[1][0] + r[0][1], s);
        q[2] = zgs_console_div(r[2][0] + r[0][2], s);
    } else if (r[1][1] > r[2][2]) {
        s = zgs_console_sqrt(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2.0f;
        q[3] = zgs_console_div(r[2][0] - r[0][2], s);
        q[0] = zgs_console_div(r[1][0] + r[0][1], s);
        q[1] = 0.25f * s;
        q[2] = zgs_console_div(r[2][1] + r[1][2], s);
    } else {
        s = zgs_console_sqrt(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2.0f;
        q[3] = zgs_console_div(r[0][1] - r[1][0], s);
        q[0] = zgs_console_div(r[2][0] + r[0][2], s);
        q[1] = zgs_console_div(r[2][1] + r[1][2], s);
        q[2] = 0.25f * s;
    }
    return 1;
}

/* The matrix on its way from a to b at r: see the comment above. */
#define XENO_STEP_TURN_AT_ONCE 0.70710678f
static int xenoStepMatrixSnapped(const float a[4][4], const float b[4][4]) {
    float qa[4], qb[4], sa[3], sb[3];
    float dot;
    int splitA, splitB;

    splitA = xenoStepSplit(a, qa, sa);
    splitB = xenoStepSplit(b, qb, sb);
    if (splitA < 0 || splitB < 0) {
        return 1;
    }
    if (splitA == 0 || splitB == 0) {
        return 0;
    }
    dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
    if (dot < 0.0f) {
        dot = -dot;
    }
    return dot < XENO_STEP_TURN_AT_ONCE;
}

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
        theta = zgs_console_acos(dot);
        sinTheta = sinf(theta);
        wa = zgs_console_div(sinf((1.0f - r) * theta), sinTheta);
        wb = zgs_console_div(sinf(r * theta), sinTheta);
    }
    for (i = 0; i < 4; i++) {
        q[i] = qa[i] * wa + qb[i] * wb;
    }
    len = zgs_console_sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (i = 0; i < 4; i++) {
        q[i] = zgs_console_div(q[i], len);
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

void x3_XenoActorStepMatrixAt(float out[4][4], const float from[4][4], const float to[4][4], float r) {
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
    const XenoStepForm *old;
    const int other = xenoStepBank ^ 1;
    const XenoPoseRecord *record;

    form->shownJoints = 0;
    if (r >= 1.0f || form->skipped) {
        return;
    }
    if (form->before < 0 || form->before >= xenoStepCount[other]) {
        if (xenoStepPlaced(actor)) {
            form->logicJoints = actor->jointMatrices;
            form->logicShadowHeight = actor->unmodeled_124;
            form->shown = 1;
            xenoStepShownActor = actor;
        }
        return;
    }
    old = &xenoStepForms[other][form->before];
    form->logicJoints = actor->jointMatrices;
    form->logicShadowHeight = actor->unmodeled_124;
    form->shown = 1;
    xenoStepShownActor = actor;
    record = xenoPoseKept(actor, xenoTickDrawLogic);
    if (record != 0) {
        XenoMatrix *joints = 0;

        if (form->joints > 0 && record->matrices == form->joints) {
            joints = xenoStepShownMatrices(form->joints);
        }
        xenoPoseSolve(record, r, joints, form->logicJoints);
        if (joints != 0) {
            form->shownJoints = joints;
            actor->jointMatrices = joints;
            if (form->joints > 1) {
                actor->vector70.x = joints[1].m[3][0];
                actor->vector70.y = joints[1].m[3][1];
                actor->vector70.z = joints[1].m[3][2];
            }
        }
    }
    if (!xenoStepPlaced(actor)) {
        xenoStepMatrixAt(actor->localMatrix, old->local.m, form->local.m, r);
    }
}

void x3_XenoActorStepAudit(unsigned long long logic, float reached) {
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

        if (form->skipped || form->before < 0 || form->before >= xenoStepCount[other]) {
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
        x3_step_pose_count(X3_STEP_POSE_ACTOR, xenoStepChecks);
        {
            const float place = xenoStepDistance(shown[3], form->local.m[3]);

            if (fabsf(reached - 1.0f) > 1.0e-4f || place > 1.0e-3f || turn > 1.0e-4f) {
                x3_step_pose_mismatch(X3_STEP_POSE_ACTOR, i, xenoTickDrawLogic, reached, place, turn);
            }
        }
    }
    /* The pose that the animation library produces again at the part reached is the logic frame's
     * pose, to the bit: the joints (with the hair and coats). */
    for (i = 0; i < xenoPoseRecordCount; i++) {
        const XenoPoseRecord *record = &xenoPoseRecords[i];
        const XenoActor *actor = record->actor;
        float place = 0.0f, turn = 0.0f;
        int m, row, column;

        if (record->logic != xenoTickDrawLogic) {
            continue;
        }
        if (record->matrices > 0 && (actor->pHrcData == 0 || actor->jointMatrices == 0 ||
                                     (int)actor->pHrcData->numTransform != record->matrices)) {
            continue;
        }
        xenoPoseSolve(record, fabsf(reached - 1.0f) <= 1.0e-4f ? 1.0f : reached, xenoPoseAuditJoints,
                      actor->jointMatrices);
        for (m = 0; m < record->matrices; m++) {
            const XenoMatrix *shown = &xenoPoseAuditJoints[m];
            const XenoMatrix *logical = &actor->jointMatrices[m];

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
        x3_step_pose_count(X3_STEP_POSE_ACTOR, xenoStepChecks);
        if (place != 0.0f || turn != 0.0f) {
            x3_step_pose_mismatch(X3_STEP_POSE_ACTOR, i, xenoTickDrawLogic, reached, place, turn);
        }
    }
}

void x3_XenoActorDrawAgainBegin(void) {
    int i;

    xenoTickDrawCursor = 0;
    xenoStepShownPool ^= 1;
    xenoStepShownCount = 0;
    for (i = 0; i < xenoStepCount[xenoStepBank]; i++) {
        xenoStepForms[xenoStepBank][i].shownJoints = 0;
    }
}

void x3_XenoActorStepRestore(void) {
    int index;

    if (xenoStepShownActor != 0) {
        for (index = 0; index < xenoStepCount[xenoStepBank]; index++) {
            if (xenoStepForms[xenoStepBank][index].shown && xenoStepActors[xenoStepBank][index] != 0) {
                xenoStepPutBack(xenoStepActors[xenoStepBank][index], &xenoStepForms[xenoStepBank][index]);
            }
        }
    }
    xenoStepDrawing = 0;
    xenoStepDrawingTick = 0;
    xenoStepShownActor = 0;
    xenoStepPlaceCount = 0;
}

static void xenoActorDrawMotionBody(XenoActor *actor, int *drewVisible);

/* Draws one actor: sets the alpha and distance fade of its parts and shadow, then the joint matrices, focus and clip
 * planes, submits its model pack and draws its children. Returns early when the alpha reaches zero or the record is not
 * a pxy model. */
void x3_XenoActorDrawMotion(XenoActor *actor) {
    XenoActor now;
    int i;

    if (!x3_StepDrawRun) {
        XenoStepForm *form = 0;

        if (zstep_active() && actor != 0 && xenoTickDrawCount < XENO_TICK_DRAW_COPIES) {
            xenoTickDrawActors[xenoTickDrawCount] = actor;
            xenoStepKeep(actor, xenoTickDrawCount);
            form = &xenoStepForms[xenoStepBank][xenoTickDrawCount];
            memcpy(form->local.m, actor->localMatrix, sizeof(form->local.m));
            xenoTickDrawCopies[xenoTickDrawCount++] = *actor;
        }
        xenoStepDrawing = form;
        xenoStepDrawingTick = 1;
        xenoActorDrawMotionBody(actor, 0);
        xenoStepDrawing = 0;
        xenoStepPutBack(actor, form);
        return;
    }
    for (i = xenoTickDrawCursor; i < xenoTickDrawCount && xenoTickDrawActors[i] != actor; i++) {
    }
    if (i >= xenoTickDrawCount) {
        int drewVisible = 0;

        /* The logic frame did not draw the actor, or kept no copy of it: it is drawn as it is. */
        if (xenoTickDrawCount < XENO_TICK_DRAW_COPIES) {
            return;
        }
        now = *actor;
        xenoActorDrawMotionBody(actor, &drewVisible);
        if (drewVisible) {
            now.resetFlags &= ~0x10000u;
        }
        *actor = now;
        return;
    }
    {
        int drewVisible = 0;

        xenoTickDrawCursor = i + 1;
        now = *actor;
        *actor = xenoTickDrawCopies[i];
        xenoStepDrawing = i < xenoStepCount[xenoStepBank] ? &xenoStepForms[xenoStepBank][i] : 0;
        xenoStepDrawingTick = 0;
        xenoActorDrawMotionBody(actor, &drewVisible);
        xenoStepDrawing = 0;
        if (i < xenoStepCount[xenoStepBank]) {
            xenoStepForms[xenoStepBank][i].shown = 0;
        }
        xenoStepShownActor = 0;
        if (drewVisible) {
            now.resetFlags &= ~0x10000u;
        }
        *actor = now;
    }
}

static void xenoActorDrawMotionBody(XenoActor *actor, int *drewVisible) {
    int keepDepthWrite;
    int renderLevel;
    float drawAlpha;
    float distanceFade;
    float alphaFactor;
    float animTime;
    PxyModelHeader *pack;
    PxyModelHeader *submitPack;
    XenoMatrix *focusMatrix;
    XenoActor *child;
    unsigned char *visibility;
    XenoMatrix *localMatrix;
    int i;

    keepDepthWrite = 0;
    drawAlpha = 1.0f;
    distanceFade = 1.0f;
    alphaFactor = 1.0f;

    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 2061);
    }
    {
        int flags;

        flags = actor->drawFlags & ~0x20000000;
        actor->drawFlags = flags;
        if (flags & 0x6) {
            actor->drawFlags = flags & ~0x2;
            return;
        }
    }
    x3_XenoActorPushMatrix(actor);
    xenoStepAfterPush(actor);
    if (actor->jointMatrices != 0 && (actor->attr & 0x2)) {
        if (actor->pHrcData == 0) {
            x3_assertFailed(x3_gXenoActorAssertHrcData, x3_gXenoActorSourceFile, 2079);
        }
        if (actor->jointMatrices == 0) {
            x3_assertFailed(x3_gXenoActorAssertMotionGlobalMat, x3_gXenoActorSourceFile, 2080);
        }
        x3_tiDrawJointDrawActor(actor, actor->jointMatrices, XenoActorLocalMatrix(actor));
        if (actor->attr & 0x4) {
            x3_XenoActorDrawCollisionRings(actor);
        }
    }
    if (actor != 0 && (pack = XenoActorModelPack(actor)) != 0 && (*(u64 *)pack & 0xFFFFFF) == XENO_PXY_TAG) {
        localMatrix = XenoActorLocalMatrix(actor);
        x3_nmlModelSetDrawMatrix(localMatrix->m);
        x3_nmlModelSetScale(&actor->scale);
        if (((unsigned char *)&actor->sourceBlock)[0] != 0xFF) {
            x3_pxySetReceiverPartList((unsigned char *)&actor->sourceBlock);
        }
        if (actor->parent != 0) {
            x3_pxySetParentModel(XenoActorModelPack(actor->parent));
            if (actor->parent->drawFlags & 0x08008000) {
                if (actor->parent->alphaScale < 1.0f) {
                    drawAlpha = actor->parent->alphaScale;
                    keepDepthWrite = 1;
                    if (drawAlpha <= 0.0f) {
                        xenoStepMarkAborted();
                        x3_pxyAbortModel();
                        return;
                    }
                }
            }
        } else {
            if (actor->drawFlags & 0x8) {
                x3_xenoActorLightBindActor(actor, &actor->localPosition);
                x3_nmlModelSetLight((XglLightSet *)&actor->light);
                if (actor->light.intensity > 0.0f) {
                    actor->drawFlags |= 0x20;
                } else {
                    actor->drawFlags &= ~0x20;
                }
                if (actor->drawFlags & 0x20) {
                    x3_nmlModelSetFlagBit40();
                }
            }
            if (actor->drawFlags & 0x200000) {
                x3_nmlModelSetFlagBit80000();
            }
            if (actor->drawFlags & 0x08008000) {
                if (actor->alphaScale < 1.0f) {
                    drawAlpha = actor->alphaScale;
                    keepDepthWrite = 1;
                    if (drawAlpha <= 0.0f) {
                        xenoStepMarkAborted();
                        x3_pxyAbortModel();
                        return;
                    }
                }
            }
        }
        if (actor->drawFlags & 0x1) {
            if (x3_gXenoActorSuppressFogFlag == 0) {
                x3_nmlModelSetFogCol(&actor->colorBlock);
                x3_nmlModelSetFogDist(actor->fogDistances[0], actor->fogDistances[1], actor->fogDistances[2],
                                      actor->fogDistances[3]);
            }
        }
        if (actor->drawFlags & 0x30000) {
            int *rangeEntry;

            rangeEntry = (int *)((unsigned char *)pack + pack->rangeOffset);
            if (rangeEntry[6] != 0) {
                keepDepthWrite = 1;
            }
            if (actor->drawFlags & 0x20000) {
                distanceFade = actor->cameraFalloff;
            }
            if (actor->drawFlags & 0x10000) {
                alphaFactor = actor->alpha;
            }
        }
        drawAlpha = drawAlpha * distanceFade * alphaFactor;
        if (drawAlpha <= 0.0f) {
            xenoStepMarkAborted();
            x3_pxyAbortModel();
            return;
        }
        if (drawAlpha < 1.0f) {
            x3_nmlModelSetStencil(1);
            if (keepDepthWrite != 0) {
                x3_nmlModelSetZwrite(1);
            }
            x3_nmlModelSetTransparency(drawAlpha);
        }
        if (actor->drawFlags & 0x400000) {
            x3_pxyEnableRenderFlag10000();
        }
        visibility = (unsigned char *)actor->visibility;
        if (actor->drawFlags & 0x1000000) {
            x3_pxyEnableRenderFlag20000();
        }
        x3_nmlModelSetHideMask(visibility);
        x3_nmlModelSetSortOffset(actor->unmodeled_0fc);
        {
            Vector4 modelPosition;

            modelPosition = actor->vector70;
            modelPosition.y = modelPosition.y + actor->unmodeled_118;
            x3_pxySetModelPosition(&modelPosition);
        }
        if (actor->resetFlags & 0x80) {
            x3_nmlModelSetFlagBit200000();
        }
        if (actor->drawFlags & 0x200) {
            x3_pxyHideModel();
        }
        if (actor->pLocalMat != 0) {
            actor->unmodeled_124 = actor->vector70.y;
            actor->unmodeled_128 = ((XenoMatrix *)actor->pLocalMat)->m[3][1] - 0.5f;
        }
        {
            /* PORT: with dynamic shadows the renderer's own shadow cascades handle distance fading
             * (kShadowDistance = 60 m), so the PS2 close-range shadow fade (unmodeled_13c, which
             * reaches 0 at 10 m for 0.25 m NPCs) must not strip shadows from nearby NPCs.
             * Likewise, many field maps (e.g. E3_UMD06, E3_SYU02, E3_CIT01, E3_HAK01..22) and
             * field scripts zero an actor's shadowStrength via setParam(id, 2, 0) because PS2's
             * planar/drop shadows glitch on ramps, slopes, stairs, layered floors or chairs; real
             * 3D shadow maps do not have those artifacts, so fall back to the stage shadow strength
             * for opaque non-XST actors when the stage itself has shadows enabled. */
            float shadowAlpha;

            if (x3_frame_dynamic_shadows()) {
                shadowAlpha = actor->unmodeled_0a0;
                if (shadowAlpha <= 0.0f && actor->xstEntry == 0 && drawAlpha >= 0.5f) {
                    GameStateBlock *stateBlock = x3_stateBlockGet();
                    if (stateBlock != 0 && stateBlock->stageModel != 0 && !(stateBlock->stageModel->attr & 0x8) &&
                        stateBlock->shadowStrength > 0.0f) {
                        shadowAlpha = stateBlock->shadowStrength;
                    }
                }
            } else {
                shadowAlpha = actor->unmodeled_0a0 * actor->unmodeled_13c;
            }
            if (0.0f < shadowAlpha && ((actor->drawFlags & 0x4000) == 0 || 0.7f <= actor->cameraFalloff)) {
                switch (actor->shadowKind) {
                case 1:
                    x3_pxySetShadowMode(1, shadowAlpha, actor->groundHeight, actor->unmodeled_12c);
                    if (actor->shadowPlaneA != 0.0f || actor->shadowPlaneB != 0.0f) {
                        x3_pxySetPlaneParams(actor->shadowPlaneA, actor->shadowPlaneB);
                    } else {
                        float planeScale;

                        planeScale = 1.0f;
                        if (3.0f <= pack->sphere.w) {
                            planeScale = 5.0f;
                        }
                        x3_pxySetPlaneParams(actor->unmodeled_124 * planeScale, actor->unmodeled_128 * planeScale);
                    }
                    break;
                case 9:
                    x3_pxySetShadowMode(5, shadowAlpha, actor->groundHeight, actor->unmodeled_12c);
                    break;
                case 8:
                    x3_pxySetShadowMode(4, shadowAlpha, actor->groundHeight, actor->unmodeled_12c);
                    x3_pxySetPlaneParams(actor->shadowPlaneA, actor->shadowPlaneB);
                    break;
                case 2:
                    x3_pxySetShadowMode(2, shadowAlpha, actor->groundHeight, actor->unmodeled_12c);
                    break;
                case 3:
                    x3_pxySetShadowMode(3, shadowAlpha, actor->groundHeight, actor->unmodeled_12c);
                    break;
                default: break;
                }
            }
        }
        if (actor->pHrcData != 0) {
            XenoHrc *hrc;
            PxyModelHeader *hrcPack;

            hrcPack = XenoActorModelPack(actor);
            hrc = actor->pHrcData;
            if (hrc->numTransform - 1 < (unsigned int)hrcPack->nJointMatrix) {
                x3_assertFailed(x3_gXenoActorAssertJointMatrixCount, x3_gXenoActorSourceFile, 2327);
            }
            if (hrcPack->nJointMatrix != 0) {
                XenoMatrix *packet;
                XenoMatrix *srcMatrices;

                packet = (XenoMatrix *)x3_xglPacketReserve(hrcPack->nJointMatrix * 4);
                srcMatrices = (XenoMatrix *)((unsigned char *)hrcPack + hrcPack->jointMatrixOffset);
                for (i = 0; i < hrcPack->nJointMatrix; i++) {
                    x3_xglMatrixMul(packet + i, actor->jointMatrices + i + 2, srcMatrices + i);
                }
                x3_pxySetJointMatrices((Matrix *)packet, (Matrix *)(actor->jointMatrices + 2));
                x3_pxySetMotionGlobalMatrices((Matrix *)(actor->jointMatrices + 2));
            }
            if (actor->attr & 0x4) {
                x3_XenoActorDrawCollisionRings(actor);
            }
            x3_tiMotionUpdateVisibility(XenoActorPackageB(actor), visibility);
            if ((actor->drawFlags & 0x100) == 0) {
                if (actor->pHrcData->focus == 0) {
                    actor->focusX = 0.0f;
                    actor->focusY = 0.0f;
                } else {
                    if (actor->pHrcData->flags & 0x4) {
                        focusMatrix =
                            actor->focusMatrices +
                            (actor->pHrcData->leadCountA + actor->pHrcData->leadCountB + actor->pHrcData->leadCountC);
                        actor->drawFlags |= 0x40;
                        actor->focusX = focusMatrix->m[3][2];
                        actor->focusY = focusMatrix->m[3][1];
                    } else {
                        actor->focusX = 0.0f;
                        actor->focusY = 0.0f;
                    }
                }
            }
        }
        if (actor->rsrc[1] != 0) {
            x3_nmlModelSetTexture((void *)actor->rsrc[1]);
        }
        if ((actor->drawFlags & 0x141801C0) != 0 || actor->sweepActive != 0) {
            if (actor->drawFlags & 0x4000000) {
                x3_pxyEnableRenderFlag40000();
            }
            if (actor->drawFlags & 0x140) {
                x3_pxySetTrackCallerValues(actor->focusX, actor->focusY);
                actor->drawFlags &= ~0x40;
                actor->drawFlags &= ~0x100;
            }
            if (actor->drawFlags & 0x80) {
                x3_pxySetTrackCallerValues(actor->groundHeight, actor->unmodeled_0fc);
            }
            if (actor->drawFlags & 0x80000) {
                x3_nmlModelSetStencil(1);
                x3_nmlModelSetZwrite(1);
                x3_nmlModelSetTransparency(actor->alpha);
                x3_pxySetClipPlaneWithAngle(&actor->clipPlaneA, &actor->clipPlaneB, &actor->clipRotation);
                actor->drawFlags &= ~0x80000;
            } else if (actor->drawFlags & 0x100000) {
                x3_pxyAddClipPlanePair(&actor->clipPlaneA, &actor->clipPlaneB);
                x3_pxyAddClipPlanePair(&actor->clipPlaneSecondA, &actor->clipPlaneSecondB);
                actor->drawFlags &= ~0x100000;
            }
            if (actor->sweepActive != 0) {
                if (pack->flags & 0x2000) {
                    unsigned char *geometry;
                    int geometryIndex;

                    geometry = (unsigned char *)pack + pack->geometryOffset;
                    memset(actor->geometryMask, 0, sizeof(actor->geometryMask));
                    for (geometryIndex = 0; geometryIndex < pack->geometryCount; geometryIndex++) {
                        if (*(u32 *)(geometry + 0x20) & 0x100000) {
                            actor->geometryMask[geometryIndex >> 5] |= 1 << (geometryIndex & 0x1F);
                        }
                        geometry += 0x70;
                    }
                }
                x3_pxySetBreakup(&actor->clipPlaneA, &actor->clipPlaneB, actor->sweepActive, actor->clipValue,
                                 actor->clipPlaneScale, actor->clipValue3, actor->geometryMask);
            }
            if (actor->drawFlags & (1u << 28)) {
                x3_pxyRenderStatusSetBit10();
            }
        }
        renderLevel = actor->renderLevel;
        if (actor->drawFlags & 0x40000) {
            renderLevel = renderLevel | 0x2;
        }
        submitPack = XenoActorModelPack(actor);
        if (actor->drawFlags & 0x800) {
            x3_pxySetStateFlag4();
        }
        if (actor->drawFlags & 0x1000) {
            x3_pxyStateSetFlag3E4Bit3();
        }
        if (actor->drawFlags & 0x2000) {
            x3_pxyStateSetDirty();
            renderLevel = renderLevel | 0x40;
        }
        if ((actor->drawFlags & 0x80000000) != 0) {
            x3_pxyForceCameraVisibleSet();
        }
        animTime = actor->animTime;
        if (zstep_active() && x3_StepShown < 1.0f && !x3_XenoActorHoldFlag && !(actor->drawFlags & 0x400)) {
            animTime -= actor->unmodeled_0ac * (1.0f - x3_StepShown);
        }
        x3_pxySetAnimTime(animTime);
        x3_pxyAddRenderLevel(renderLevel);
        if (submitPack->subPackOffset == 0) {
            Matrix *shownParts = xenoPartsEvalForDraw(actor, submitPack);
            if (shownParts != 0) {
                x3_nmlModelSetPartMatrices(shownParts);
            }
        }
        x3_pxySubmitModel(submitPack);
        if (x3_pxyIsModelHidden() != 0) {
            if ((actor->drawFlags & 0x80000000) == 0) {
                actor->resetFlags |= 0x10000;
            }
        } else {
            actor->resetFlags &= ~0x10000;
            if (drewVisible != 0) {
                *drewVisible = 1;
            }
        }
        if (submitPack->subPackOffset != 0) {
            x3_pxySetParentModel(submitPack);
            x3_nmlModelSetDrawMatrix(localMatrix->m);
            if (actor->drawFlags & 0x1) {
                if (x3_gXenoActorSuppressFogFlag == 0) {
                    x3_nmlModelSetFogCol(&actor->colorBlock);
                    x3_nmlModelSetFogDist(actor->fogDistances[0], actor->fogDistances[1], actor->fogDistances[2],
                                          actor->fogDistances[3]);
                }
            }
            if (actor->drawFlags & 0x8) {
                x3_nmlModelSetLight((XglLightSet *)&actor->light);
            }
            if (actor->rsrc[1] != 0) {
                x3_nmlModelSetTexture((void *)actor->rsrc[1]);
            }
            if (actor->drawFlags & 0x10000) {
                x3_nmlModelSetStencil(1);
                x3_nmlModelSetZwrite(1);
                x3_nmlModelSetTransparency(actor->alpha);
                if (actor->alpha <= 0.0f) {
                    x3_pxyAbortModel();
                    return;
                }
            } else if (actor->drawFlags & 0x40000000) {
                x3_nmlModelSetPartStrengths(actor->partAlpha);
                x3_nmlModelSetTransparency(1.0f);
            }
            x3_nmlModelSetHideMask(actor->subVisibility);
            x3_pxySetAnimTime(animTime);
            x3_pxyAddRenderLevel(renderLevel);
            {
                PxyModelHeader *subPackHeader = (PxyModelHeader *)((unsigned char *)submitPack + submitPack->subPackOffset);
                Matrix *shownParts = xenoPartsEvalForDraw(actor, subPackHeader);
                if (shownParts != 0) {
                    x3_nmlModelSetPartMatrices(shownParts);
                }
                x3_pxySubmitModel(subPackHeader);
            }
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
    for (i = 0; i < 8; i++) {
        child = actor->children[i];
        if (child != 0) {
            x3_XenoActorDrawMotion(child);
        }
    }
}

/* Sets the shadow plane parameters (shadowPlaneA, shadowPlaneB) of every active record. */
void x3_XenoActorSetShadowPlanes(float planeA, float planeB) {
    int i;

    for (i = 0; i < x3_XenoActorPoolCount; i++) {
        XenoActor *actor = ((XenoActor **)x3_XenoActorActiveTable)[i];
        if (actor != 0) {
            actor->shadowPlaneA = planeA;
            actor->shadowPlaneB = planeB;
        }
    }
}

/* XenoActorReleaseAll: releases every record in the active table. */
void x3_XenoActorReleaseAll(void) {
    int activeIndex;
    XenoActor *activeRecord;

    activeIndex = 0;
    if (x3_XenoActorPoolCount > 0) {
        do {
            activeRecord = x3_XenoActorActiveTable[activeIndex];
            activeIndex += 1;
            if (activeRecord != 0) {
                x3_XenoActorRelease(activeRecord);
            }
        } while (activeIndex < x3_XenoActorPoolCount);
    }
}

/* Per-frame update of the active records: XenoActorUpdateJointAttach for every live record without drawFlags 0x400,
 * then, unless the hold flag is set, XenoActorUpdateTree for every live root record (no parent) without drawFlags
 * 0x400. */
void x3_XenoActorDoit(void) {
    XenoActor *actor;
    int i;

    i = 0;
    if (x3_XenoActorPoolCount > 0) {
        do {
            actor = x3_XenoActorActiveTable[i];
            i++;
            if (actor != 0 && !(actor->attr & 0x8) && (actor->drawFlags & 0x400) == 0) {
                x3_XenoActorUpdateJointAttach(actor);
            }
        } while (i < x3_XenoActorPoolCount);
    }
    if (x3_XenoActorHoldFlag == 0) {
        i = 0;
        if (x3_XenoActorPoolCount > 0) {
            do {
                actor = x3_XenoActorActiveTable[i];
                i++;
                if (actor != 0 && !(actor->attr & 0x8) && !(actor->drawFlags & 0x400) && !actor->parent) {
                    x3_XenoActorUpdateTree(actor);
                }
            } while (i < x3_XenoActorPoolCount);
        }
    }
}

void x3_ACT_DrawShadowBegin(void);
void x3_ACT_DrawShadowEnd(void);
void x3_actorDrawShadowByType(XenoActor *actor);

/* PORT: shortest-angle interpolation for an actor's Euler rotation during the classic shadow pass. */
static float xenoStepAngleAt(float from, float to, float r) {
    const float pi = 3.14159265f;
    float turn = to - from;

    while (turn > pi) {
        turn -= 2.0f * pi;
    }
    while (turn < -pi) {
        turn += 2.0f * pi;
    }
    return from + turn * r;
}

/* PORT: draws one actor's classic ground shadow from its interpolated pose at x3_StepShown and
 * restores the logical pose immediately after so shadows stay attached to moving actors above 30 fps. */
static void xenoStepDrawShadow(XenoActor *actor) {
    const float r = x3_StepShown;
    const int other = xenoStepBank ^ 1;
    const Vector4 savedPosition = actor->position;
    const Vector4 savedRotation = actor->rotation;
    const Vector4 savedRoot = actor->vector70;
    const float savedGroundHeight = actor->collision[0].distance;
    XenoMatrix *const savedJoints = actor->jointMatrices;
    float savedLocal[4][4];
    int placed = 0;
    int i;

    memcpy(savedLocal, actor->localMatrix, sizeof(savedLocal));
    for (i = 0; i < xenoStepPlaceCount; i++) {
        if (xenoStepPlaceActors[i] == actor) {
            actor->position = xenoStepPlacePositions[i];
            actor->rotation = xenoStepPlaceRotations[i];
            x3_XenoActorPushMatrix(actor);
            placed = 1;
            break;
        }
    }
    for (i = 0; i < xenoStepCount[xenoStepBank]; i++) {
        if (xenoStepActors[xenoStepBank][i] == actor && !xenoStepForms[xenoStepBank][i].skipped) {
            const XenoStepForm *form = &xenoStepForms[xenoStepBank][i];

            if (form->before >= 0 && form->before < xenoStepCount[other]) {
                const XenoStepForm *old = &xenoStepForms[other][form->before];

                if (!placed) {
                    actor->position.x = old->position.x + (form->position.x - old->position.x) * r;
                    actor->position.y = old->position.y + (form->position.y - old->position.y) * r;
                    actor->position.z = old->position.z + (form->position.z - old->position.z) * r;
                    actor->rotation.x = xenoStepAngleAt(old->rotation.x, form->rotation.x, r);
                    actor->rotation.y = xenoStepAngleAt(old->rotation.y, form->rotation.y, r);
                    actor->rotation.z = xenoStepAngleAt(old->rotation.z, form->rotation.z, r);
                    xenoStepMatrixAt(actor->localMatrix, old->local.m, form->local.m, r);
                }
                if (old->groundHeight != -1000.0f && form->groundHeight != -1000.0f &&
                    fabsf(form->groundHeight - old->groundHeight) <= XENO_STEP_PLACE) {
                    actor->collision[0].distance = old->groundHeight + (form->groundHeight - old->groundHeight) * r;
                }
                if (form->shownJoints != 0) {
                    actor->jointMatrices = form->shownJoints;
                    if (form->joints > 1) {
                        actor->vector70.x = form->shownJoints[1].m[3][0];
                        actor->vector70.y = form->shownJoints[1].m[3][1];
                        actor->vector70.z = form->shownJoints[1].m[3][2];
                    }
                }
            }
            break;
        }
    }
    x3_actorDrawShadowByType(actor);
    actor->position = savedPosition;
    actor->rotation = savedRotation;
    actor->vector70 = savedRoot;
    actor->collision[0].distance = savedGroundHeight;
    actor->jointMatrices = savedJoints;
    memcpy(actor->localMatrix, savedLocal, sizeof(savedLocal));
}

/* Draws the root records of the active table (XenoActorDrawMotion), then their shadows when one has shadow mode 6 or 7
 * (ACT_DrawShadowBegin and ACT_DrawShadowEnd around actorDrawShadowByType). Clears gXenoActorSuppressFogFlag at the
 * end. */
void x3_XenoActorDisp(void) {
    int i;
    int drawShadows;
    XenoActor *actor;

    drawShadows = 0;
    x3_pxyAbortModel();
    if (!x3_StepDrawRun) {
        xenoTickSuppressFog = x3_gXenoActorSuppressFogFlag;
        if (xenoTickDrawLogic != x3_xglStepLogicFrame()) {
            xenoStepLogicBegin(x3_xglStepLogicFrame(), xenoTickDrawLogic);
            xenoTickDrawLogic = x3_xglStepLogicFrame();
            xenoTickDrawCount = 0;
        }
    } else {
        x3_gXenoActorSuppressFogFlag = xenoTickSuppressFog;
    }
    for (i = 0; i < x3_XenoActorPoolCount; i++) {
        actor = ((XenoActor **)x3_XenoActorActiveTable)[i];
        if (actor != 0 && !(actor->attr & 0x8) && actor->parent == 0) {
            x3_XenoActorDrawMotion(actor);
            if (0.0f < actor->unmodeled_0a0 * actor->unmodeled_13c) {
                if ((unsigned short)(actor->shadowKind - 6) < 2) {
                    drawShadows = 1;
                }
            }
        }
    }
    if (x3_frame_dynamic_shadows()) {
        for (i = 0; i < x3_XenoActorPoolCount; i++) {
            actor = ((XenoActor **)x3_XenoActorActiveTable)[i];
            if (actor != 0 && !(actor->attr & 0x8)) {
                x3_actorDrawShadowByType(actor);
            }
        }
    } else if (drawShadows) {
        const int interpShadow = zstep_active() && x3_StepShown < 1.0f;

        x3_ACT_DrawShadowBegin();
        for (i = 0; i < x3_XenoActorPoolCount; i++) {
            actor = ((XenoActor **)x3_XenoActorActiveTable)[i];
            if (actor != 0 && !(actor->attr & 0x8)) {
                if (interpShadow) {
                    xenoStepDrawShadow(actor);
                } else {
                    x3_actorDrawShadowByType(actor);
                }
            }
        }
        x3_ACT_DrawShadowEnd();
    }
    x3_gXenoActorSuppressFogFlag = 0;
}

/* Returns the index of the first geometry entry (112 bytes each, from the model pack's geometryOffset) whose name
 * matches partName; -1 when none matches or the record has no pxy model. */
int x3_XenoActorFindPart(XenoActor *actor, const char *partName) {
    PxyModelHeader *partPack;
    unsigned char *partGeometryEntry;
    int i;

    if (actor != 0 && partName != 0) {
        partPack = XenoActorModelPack(actor);
        if (partPack != 0 && (*(u64 *)partPack & 0xFFFFFF) == XENO_PXY_TAG) {
            partGeometryEntry = BYTE_OFFSET(partPack, partPack->geometryOffset);
            i = 0;
            if (partPack->geometryCount > 0) {
                for (; i < partPack->geometryCount; i++) {
                    if (strcmp(partGeometryEntry, partName) == 0) {
                        return i;
                    }
                    partGeometryEntry += 112;
                }
            }
        }
    }
    return -1;
}

/* Sets the visibility bit of the first geometry entry named partName (sub-pack first, then the main pack). Returns 1
 * when a part matched, otherwise 0. */
int x3_XenoActorHidePart(XenoActor *actor, const char *partName) {
    PxyModelHeader *pack;
    PxyModelHeader *subPack;
    unsigned char *geom;
    unsigned char *subGeom;
    int i;

    if (actor != 0 && partName != 0 && (pack = XenoActorModelPack(actor)) != 0 &&
        (*(u64 *)pack & 0xFFFFFF) == XENO_PXY_TAG) {
        geom = BYTE_OFFSET(pack, pack->geometryOffset);
        if (pack->subPackOffset != 0) {
            subPack = (PxyModelHeader *)BYTE_OFFSET(pack, pack->subPackOffset);
            subGeom = BYTE_OFFSET(subPack, subPack->geometryOffset);
            for (i = 0; i < subPack->geometryCount; i++) {
                if (strcmp(subGeom, partName) == 0) {
                    actor->subVisibility[i >> 5] |= 1 << (i & 31);
                    return 1;
                }
                subGeom += 112;
            }
        }
        for (i = 0; i < pack->geometryCount; i++) {
            if (strcmp(geom, partName) == 0) {
                actor->visibility[i >> 5] |= 1 << (i & 31);
                return 1;
            }
            geom += 112;
        }
    }
    return 0;
}

/* Clears the visibility bit of the first geometry entry named partName (sub-pack first, then the main pack). Returns 1
 * when a part matched, otherwise 0. */
int x3_XenoActorShowPart(XenoActor *actor, const char *partName) {
    PxyModelHeader *pack;
    PxyModelHeader *subPack;
    unsigned char *geom;
    unsigned char *subGeom;
    int i;

    if (actor != 0 && partName != 0 && (pack = XenoActorModelPack(actor)) != 0 &&
        (*(u64 *)pack & 0xFFFFFF) == XENO_PXY_TAG) {
        geom = BYTE_OFFSET(pack, pack->geometryOffset);
        if (pack->subPackOffset != 0) {
            subPack = (PxyModelHeader *)BYTE_OFFSET(pack, pack->subPackOffset);
            subGeom = BYTE_OFFSET(subPack, subPack->geometryOffset);
            for (i = 0; i < subPack->geometryCount; i++) {
                if (strcmp(subGeom, partName) == 0) {
                    actor->subVisibility[i >> 5] &= ~(1 << (i & 31));
                    return 1;
                }
                subGeom += 112;
            }
        }
        for (i = 0; i < pack->geometryCount; i++) {
            if (strcmp(geom, partName) == 0) {
                actor->visibility[i >> 5] &= ~(1 << (i & 31));
                return 1;
            }
            geom += 112;
        }
    }
    return 0;
}

/* Sets reset flag 0x400 so the next frame update shifts the joints with XenoActorShiftJoints. */
void x3_XenoActorRequestJointShift(XenoActor *actor) {
    actor->resetFlags |= 0x400;
}

/* Adds (shiftDirection > 0) or subtracts the root offset vector70 from the translation of every joint record, on each
 * axis whose flag is non-zero. Does nothing without an HRC. */
void x3_XenoActorShiftJoints(XenoActor *actor, int shiftDirection, int moveX, int moveY, int moveZ) {
    XenoHrc *hrcData;
    XenoJointRecord *jointRecordBase;
    u32 i;

    hrcData = actor->pHrcData;
    if (hrcData == 0) {
        return;
    }
    if (shiftDirection > 0) {
        for (i = 0; i < hrcData->jointRecordCount; i++) {
            if (moveX) {
                jointRecordBase = actor->jointRecords;
                jointRecordBase[i].translation.vector.x += actor->vector70.x;
            }
            if (moveY) {
                jointRecordBase = actor->jointRecords;
                jointRecordBase[i].translation.vector.y += actor->vector70.y;
            }
            if (moveZ) {
                jointRecordBase = actor->jointRecords;
                jointRecordBase[i].translation.vector.z += actor->vector70.z;
            }
        }
    } else {
        for (i = 0; i < hrcData->jointRecordCount; i++) {
            if (moveX) {
                jointRecordBase = actor->jointRecords;
                jointRecordBase[i].translation.vector.x -= actor->vector70.x;
            }
            if (moveY) {
                jointRecordBase = actor->jointRecords;
                jointRecordBase[i].translation.vector.y -= actor->vector70.y;
            }
            if (moveZ) {
                jointRecordBase = actor->jointRecords;
                jointRecordBase[i].translation.vector.z -= actor->vector70.z;
            }
        }
    }
}

/* Resets the solver bodies of the actor's package from the hierarchy dynamics: runs XenoActorWrapRotation, then for
 * each dynamics body copies its position to the solver body's position and previous position and sets its accumulator
 * to (0, 0, 0, 1). */
void x3_XenoActorResetSolverBodies(XenoActor *actor) {
    TiMRPackage *package;
    TiHrcDynamics *dynamics;
    TiSolverState *solverBody;
    TiCollEntry *collEntries;
    unsigned int i;
    AlignedVector4 unitVector;

    package = XenoActorPackageB(actor);
    if (package->hrcData == 0) {
        return;
    }
    dynamics = (TiHrcDynamics *)BYTE_OFFSET(package->hrcData, package->hrcData->dynamicsOffset);
    solverBody = package->dynMat;
    x3_XenoActorWrapRotation(actor);
    xenoPoseMarkCut(actor);
    if (solverBody == 0) {
        return;
    }
    for (i = 0; i < package->hrcData->dynamicsCount; i++) {
        memset(&unitVector, 0, sizeof(unitVector));
        unitVector.w = 1.0f;
        QuadwordCopy(&solverBody[i].position, &dynamics->bodyPosition);
        QuadwordCopy(solverBody[i].previous_position, &dynamics->bodyPosition);
        QuadwordCopy(&solverBody[i].accumulator, &unitVector);
        collEntries = dynamics->entries;
        dynamics = (TiHrcDynamics *)BYTE_OFFSET(
            collEntries,
            (dynamics->sphereCount + dynamics->matrixCount + dynamics->capsuleCount) * sizeof(TiCollEntry));
    }
}

/* Copies position to previousPosition and rotation to angle, wraps the three angles into [0, 2*pi) and sets
 * XENO_FLAG_SKIP_DELTA. */
void x3_XenoActorWrapRotation(XenoActor *actor) {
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
    actor->resetFlags |= XENO_FLAG_SKIP_DELTA;
}

/* Moves the actor to its transformed position on the selected axes (moveX, moveY, moveZ) and shifts every joint record
 * back by the actor's offset on those axes. */
void x3_XenoActorApplyRootOffset(XenoActor *actor, int moveX, int moveY, int moveZ) {
    Vector4 point;
    XenoHrc *hrcData;
    XenoJointRecord *jointRecordBase;
    u32 i;

    hrcData = actor->pHrcData;
    x3_XenoActorPushMatrix(actor);
    x3_xglCurMatrixSet(actor->localMatrix);
    x3_xglCurApplyVector(&point, &actor->vector70);
    if (moveX) {
        actor->position.x = point.x;
    }
    if (moveY) {
        actor->position.y = point.y;
    }
    if (moveZ) {
        actor->position.z = point.z;
    }
    for (i = 0; i < hrcData->jointRecordCount; i++) {
        if (moveX) {
            jointRecordBase = actor->jointRecords;
            jointRecordBase[i].translation.vector.x -= actor->vector70.x;
        }
        if (moveY) {
            jointRecordBase = actor->jointRecords;
            jointRecordBase[i].translation.vector.y -= actor->vector70.y;
        }
        if (moveZ) {
            jointRecordBase = actor->jointRecords;
            jointRecordBase[i].translation.vector.z -= actor->vector70.z;
        }
    }
}

/* Sets bit 0x200 of state A. */
void x3_XenoActorSetStateBit200(XenoActor *actor) {
    x3_tiWordSetBits(XenoActorStateA(actor), 512);
}

/* Sets flag 0x10 on the first state, copies the target into the state at +0x590 and shifts the point at +0x5B0 into
 * +0x5A0; with resetFlags bit 0x100, draws the point's axes at 1.5. */
void x3_XenoActorSetFocusTarget(XenoActor *actor, Vector4 *focusPoint) {
    f32 matrix[4][4];

    x3_tiWordSetBits(XenoActorStateA(actor), 16);
    QuadwordCopy(XenoActorFocusVector(actor), focusPoint);
    QuadwordCopy(&actor->focusCopy, &actor->focusSource);
    if (actor->resetFlags & 0x100) {
        x3_xglCurSetTranslate(XenoActorFocusVector(actor));
        x3_xglCurMatrixGet(matrix);
        x3_tiDrawJointDrawAxes(matrix, 1.5f);
    }
}

/* Sets the node index that the aim solver of package B targets (TiMRPackage.targetNode, read by TiMotionSolver). */
void x3_XenoActorSetAimTargetNode(XenoActor *actor, int value) {
    XenoActorPackageB(actor)->targetNode = value;
}

/* Reads the two bounds of entry idx of the slot's range table as ints; 0 when the table or entry is missing or the
 * bounds are inverted. */
int x3_XenoActorGetSlotRange(XenoActor *actor, int motionSlot, unsigned int motionRangeIndex, int *motionRangeStart,
                             int *motionRangeEnd) {
    OffsetTable *motionTable;
    TiOffsetEntry *motionRangeEntry;

    if (actor == 0) {
        x3_assertFailed(x3_gXenoActorExprPact, x3_gXenoActorSourceFile, 2988);
    }
    motionTable = XenoActorSlotTable(actor, motionSlot);
    if (motionTable == 0) {
        return 0;
    }
    if (motionRangeIndex < motionTable->count) {
        motionRangeEntry = (TiOffsetEntry *)BYTE_OFFSET(motionTable, *(motionTable->entryOffsets + motionRangeIndex));
        if (!(motionRangeEntry->rangeMin > motionRangeEntry->rangeMax)) {
            *motionRangeStart = motionRangeEntry->rangeMin;
            *motionRangeEnd = motionRangeEntry->rangeMax;
            return 1;
        }
    }
    return 0;
}

/* XenoActorGetPoolCount: returns the pool count XenoActorPoolCount. */
int x3_XenoActorGetPoolCount(void) {
    return x3_XenoActorPoolCount;
}

/* Calls XenoActorPushMatrix with the actor and vector, sets the matrix at +0xB0 and applies it to the vector through
 * +0x70. */
void x3_XenoActorTransformOffset(XenoActor *actor, Vector4 *vector) {
    x3_XenoActorPushMatrix(actor);
    x3_xglCurMatrixSet(&actor->localMatrix);
    x3_xglCurApplyVector(vector, &actor->vector70);
}

/* The pool and the matrix heap of the original were static blocks made of several objects (60896 bytes of pool
 * followed by seven buffers, 35712 bytes of heap followed by four), which the code used as one block each. The port
 * keeps them as single objects, xenoActorPoolBuffer and xenoActorHeapBuffer above. */

int x3_xenoActorHrcItemLabel[] = {96, 170, 96, 255};

XenoActor *x3_XenoActorPool = (XenoActor *)xenoActorPoolBuffer;

XenoActor **x3_XenoActorActiveTable =
    (XenoActor **)(xenoActorPoolBuffer + XENO_ACTOR_DEFAULT_COUNT * sizeof(XenoActor));

int x3_XenoActorHoldFlag = 0;

int x3_gXenoActorSuppressFogFlag = 0;

float x3_XenoActorFadeDistanceScale = 1.0f;
