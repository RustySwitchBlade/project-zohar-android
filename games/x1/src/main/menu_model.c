#include "common.h"
#include "main/menu_model.h"
#include "main/menu_pages_draw.h"
#include "main/step_loop.h"
#include "main/xgl_light.h"
#include "main/xgl_studio.h"
#include "shared.h"
#include "main/xgl_task.h"
#include "main/act_1.h"
#include "main/xgl_2.h"
#include "main/xgl_pad.h"
#include "main/act_2.h"
#include "main/menu_1.h"
#include "menu_1.h"
#include "main/nml_model_set.h"
#include "main/window_tex_load.h"
#include "main/xgl_camera.h"
#include "main/xgl_font.h"
#include "engine/zgs_vec.h"
#include "x1_field_screens.h"
#include "x1_nml.h"
#include "x1_frame.h"
#include "zohar/zr.h"

/* Resource regions: the memory pool is cut into MENU_MODEL_REGION_COUNT
 * regions and resource requests queue in MENU_MODEL_REGION_COUNT records. */
#define MENU_MODEL_REGION_COUNT 16
#define MENU_MODEL_SUBWINDOW_COUNT 3

/* MenuModelFlag */
#define MENU_MODEL_FLAG_BREAK 1         /* cancel everything (MenuModelAllBreak) */
#define MENU_MODEL_FLAG_MOTION_LOADED 2 /* menu motion pack is resident */

/* Resource ids with this bit select the shared menu motion pack. */
#define MENU_MODEL_MOTION_ID_FLAG 0x8000
#define MENU_MODEL_MEMORY_TYPE_MOTION 4

/* MenuModelMemorySet layouts, named for the screen that selects them. */
enum {
    MENU_MODEL_MEMORY_NONE = -1, /* set by MenuModelMemoryInit */
    MENU_MODEL_MEMORY_MAIN_MENU = 10,
    MENU_MODEL_MEMORY_AGWS = 11,
    MENU_MODEL_MEMORY_TRIPLE_UNIT = 12, /* three full unit regions */
    MENU_MODEL_MEMORY_SHOP = 20
};

/* Unit and weapon task phases (taskPhase). */
enum {
    MENU_MODEL_PHASE_INIT = 0,
    MENU_MODEL_PHASE_WAIT_RESOURCE = 1,
    MENU_MODEL_PHASE_SPAWN = 2,
    MENU_MODEL_PHASE_RUN = 10,
    MENU_MODEL_PHASE_END = 255
};

/* Draw types MenuModelUnitOpen / MenuModelWeaponOpen apply to an actor. */
enum {
    MENU_MODEL_DRAW_SHOW = 0, /* fully opaque */
    MENU_MODEL_DRAW_HIDE = 1, /* fully transparent */
    MENU_MODEL_DRAW_FADE_IN = 2,
    MENU_MODEL_DRAW_FADE_OUT = 3,
    MENU_MODEL_DRAW_FADE_OUT_PARTIAL = 4 /* stops at a minimum opacity */
};

/* Unit model ids: characters 1..11, AGWS units 17..28. */
#define MENU_MODEL_CHARACTER_COUNT 11
#define MENU_MODEL_AGWS_ID_BASE 17
#define MENU_MODEL_AGWS_COUNT 12

#define MENU_MODEL_PIXEL_ALPHA 0x75

typedef struct MenuModelScaleLimits {
    float value[2];
} MenuModelScaleLimits;

/*
 * +0x1: MenuModelSubWindowBreak sets this to -1 (0xFF) before calling
 * MenuModelSubWindowMainSub, which compares the byte as unsigned.
 */
struct MenuModelSubWindowAccess {
    /* The interface anchor (ZR_ANCHOR_) of the window that holds the sub window, taken from
     * x1_frame_anchor when the sub window is set: where its camera window lies across a wide
     * picture. */
    unsigned char anchor;
    unsigned char closeFlag;
    unsigned char studioId;
    unsigned char mode;
    short x;
    short y;
    short width;
    short height;
    StudioCamera *camera;
};

/* One memory region returned by MenuModelMemoryGet: the files of one model. */
struct MenuModelResourceAccess {
    unsigned char status;
    unsigned char memoryType;
    unsigned short resourceId;
    void *file[6];
};

/*
 * The menu-model "memory" state buffer. MenuModelMenuMotionCheck reads state;
 * MenuModelMemoryInit sets base and size; MenuModelMemorySet lays out the sixteen
 * resource regions; MenuModelMemoryGet and MenuModelResourceCancel3 use them.
 */
typedef struct MenuModelMemoryStateBuffer {
    int state;  /* +0x0: memory-state code; 10-12 or 20 support menu motion */
    void *base; /* +0x4 */
    int size;   /* +0x8 */
    MenuModelResourceAccess regions[MENU_MODEL_REGION_COUNT]; /* +0xC */
} MenuModelMemoryStateBuffer;

/* Record zero is the active request; the remaining fifteen records are queued.
 * MenuModelResourceMain moves a queued record into zero and forwards loadParam.
 */
typedef struct MenuModelResourceRequestRecord {
    unsigned short resourceId;
    /* The requester's slot: it receives the region, or MENU_MODEL_RESOURCE_FAILED where the
     * original stored the word -1. */
    MenuModelResourceAccess **result;
    MenuModelUnit *loadParam; /* the weapon whose own motion is looked up, or null */
} MenuModelResourceRequestRecord;

typedef struct MenuModelResourceStateBuffer {
    unsigned int resetWord;
    struct MenuModelResourceAccess *resource;
    MenuModelResourceRequestRecord requests[MENU_MODEL_REGION_COUNT];
    MenuModelResourceAccess *motionHandle;
} MenuModelResourceStateBuffer;

extern XglTaskScheduler *x1_MenuModelTask;
extern XglTaskScheduler *x1_MenuTask;

/* The task slot of a menu model: the scheduler links and the record it runs. */
typedef struct MenuModelTask {
    XglTaskPrefix task;
    MenuModelUnit *record;
} MenuModelTask;

_Static_assert(sizeof(MenuModelTask) <= 0x80, "a menu model task fits a task slot");

/* The records of the menu model tasks. */
static MenuModelUnit menuModelRecords[MENU_MODEL_TASK_COUNT];

/* The value a request slot receives when no region of its memory type is free or the load
 * is cancelled. The original stored the word -1, which its tasks tested as a negative
 * address. */
static MenuModelResourceAccess menuModelResourceFailed;
#define MENU_MODEL_RESOURCE_FAILED (&menuModelResourceFailed)

/* Whether a request slot holds a loaded region. */
static int MenuModelResourceValid(const MenuModelResourceAccess *resource) {
    return resource != 0 && resource != MENU_MODEL_RESOURCE_FAILED;
}

/* The record a task of the menu model scheduler runs. */
static MenuModelUnit *MenuModelRecord(XglTaskPrefix *task) {
    return ((MenuModelTask *)task)->record;
}

/* Takes a task from the scheduler and binds a free record to it. Returns the record, or 0. */
static MenuModelUnit *MenuModelTaskEntry(int (*callback)(XglTaskPrefix *task)) {
    XglTaskPrefix *task;
    int i;

    for (i = 0; i < MENU_MODEL_TASK_COUNT; i++) {
        if (menuModelRecords[i].task == 0) {
            break;
        }
    }
    if (i == MENU_MODEL_TASK_COUNT) {
        return 0;
    }
    task = x1_xglTaskEntryNext(x1_MenuModelTask, callback, x1_MenuModelTask != 0 ? x1_MenuModelTask->active_tail : 0);
    if (task == 0) {
        return 0;
    }
    ((MenuModelTask *)task)->record = &menuModelRecords[i];
    menuModelRecords[i].task = task;
    return &menuModelRecords[i];
}

/*
 * The model files and texture sets of the load in progress. The scene renderer draws a
 * model through the twin registered for the address of its file, so each of them gets its
 * twin once the read has ended (MenuModelResourceMain); a cancelled load forgets them.
 */
#define MENU_MODEL_TWIN_FILES 4
static struct {
    char path[0x80];
    const void *data;
} menuModelTwins[MENU_MODEL_TWIN_FILES];
static int menuModelTwinCount;

extern void x1_MenuLoadFile(const char *name, void *buffer);

/* Starts the read of one file of a resource with MenuLoadFile and keeps a model file or a
 * texture set for its twin. */
static void MenuModelLoadFile(const char *name, void *buffer) {
    size_t length = strlen(name);

    if (length > 4 && length < sizeof(menuModelTwins[0].path) && menuModelTwinCount < MENU_MODEL_TWIN_FILES &&
        (strcmp(name + length - 4, ".lex") == 0 || strcmp(name + length - 4, ".xtx") == 0)) {
        strcpy(menuModelTwins[menuModelTwinCount].path, name);
        menuModelTwins[menuModelTwinCount].data = buffer;
        menuModelTwinCount++;
    }
    x1_MenuLoadFile(name, buffer);
}

static void MenuModelTwinsRegister(void) {
    int i;

    for (i = 0; i < menuModelTwinCount; i++) {
        x1_nml_twin_register_file(menuModelTwins[i].path, menuModelTwins[i].data);
    }
    menuModelTwinCount = 0;
}

/* The controllers: the menu controls read the held buttons of the direction set. */
extern XglPadRecord x1_PadData[2];
extern const MenuModelScaleLimits x1_minimumScaleTable[];
extern const MenuModelScaleLimits x1_maximumScaleTable[];
extern const char x1_navelRotationXFormat[16];
extern const char x1_navelRotationYFormat[16];
extern const char x1_navelRotationZFormat[16];
extern const char x1_navelScaleXFormat[16];

struct FpkHeader;
void *x1_dataFpkAdrGet(struct FpkHeader *fpk);
void x1_ACT_updateDefault(Actor *x1_actor);
void x1_MenuModelResourceRequest(MenuModelResourceAccess **result, unsigned short resourceId, MenuModelUnit *loadParam);
void x1_MenuModelUnitActorSet(MenuModelUnit *unit);
void x1_nmlModelUseSubWindow(unsigned int studioId, int enabled);
void x1_nmlModelDirectDraw(int mode, void (*draw)(void *user), void *user);
void x1_xglCameraSetWindow(StudioCamera *camera, int x, int y, int width, int height);
extern void x1_MenuLoadFile(const char *name, void *buffer);

/* With OV01 loaded, this import resolves to dataMotNameGetMenu. */
extern int x1_dataMotNameGetMenu(char *name, int modelId, int weaponIndex);

static void MenuModelDrawTypeSet(Actor *x1_actor, int drawType);
void x1_MenuModelWeaponOpen(MenuModelUnit *unit, int drawType, int weaponIndex);
void x1_MenuModelResourceMain(void);
void x1_MenuModelResourceInit(void);
void x1_MenuModelSubWindowinit(void);
void x1_MenuModelResourceCancel(void);
void x1_MenuModelResourceCancel3(MenuModelUnit *unit);
static void MenuModelSubWindowMainSub(MenuModelUnit *unit);
static void ActorAndResourceDispose(Actor **actorSlot, MenuModelResourceAccess **resourceSlot, int mode);


void x1_ACT_dispose(Actor *x1_actor);
extern short x1_dataWidGet(unsigned int wid);
void x1_ACT_setHand(Actor *x1_actor, int mask);
void x1_xglLightIntensityAmbient(StudioLight *lightSet, const XglLightQuadword *intensity);
void x1_xglLightIntensityParallel(StudioLight *lightSet, unsigned int index, const XglLightQuadword *intensity);
void x1_xglLightDirection(StudioLight *lightSet, unsigned int index, const Vector4 *source);
static void CreateInit(MenuModelUnit *unit);
void x1_MenuModelWeaponActorSet(MenuModelUnit *unit, MenuModelUnit *weapon);
short x1_dataCidGet(unsigned int cid);
void *x1_dataUnitOrgGet(int unitOrgId);

static unsigned short guno_eid_tbl[29];

XglTaskScheduler *x1_MenuModelTask = 0;

int x1_MenuModelFlag = 0;

/* Resource ids for the unit model ids from 34 on: MenuModelCreate indexes
   this table with modelId - 34. */
static unsigned short guno_eid_tbl[29] = {0x4001, 0x4002, 0x4003, 0x4004, 0x4005, 0x4006, 0x4007, 0x4008,
                                          0x4009, 0x400A, 0x400B, 0x400C, 0x400D, 0x400E, 0x400F, 0x4010,
                                          0x4011, 0x4012, 0x4013, 0x4014, 0x4015, 0x4016, 0x4017, 0x4018,
                                          0x4019, 0x4001, 0x4002, 0x4003, 0x4037};

MenuModelMemoryStateBuffer x1_MenuModelMemoryState = {0};

MenuModelResourceStateBuffer x1_MenuModelResourceState = {0};

MenuModelSubWindowAccess x1_MenuModelSubWindow[MENU_MODEL_SUBWINDOW_COUNT] = {{0}};

/* Shared fade-step values used by the draw-type routines below. */
float x1_modelDrawOpen01Step = 0.1f;

float x1_modelDrawClose01Step = 0.1f;

float x1_modelDrawClose02Step = 0.1f;

float x1_modelDrawClose02MinProgress = 0.2f;

/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */
const char x1_wpMeqpMotionPath[0x18] = "data\\motion\\wp_meqp.fpk";

/* Clears the region table and lays out the resource regions for a memory state. */
void x1_MenuModelMemorySet(int state) {
    MenuModelMemoryStateBuffer *memoryState;
    MenuModelResourceAccess *region;
    unsigned char *memory;
    int i;

    x1_MenuModelFlag = 0;
    x1_MenuModelMemoryState.state = state;
    for (i = 0; i < MENU_MODEL_REGION_COUNT; i++) {
        x1_MenuModelMemoryState.regions[i].status = 0;
        x1_MenuModelMemoryState.regions[i].memoryType = 0;
        x1_MenuModelMemoryState.regions[i].resourceId = 0;
    }
    memoryState = &x1_MenuModelMemoryState;
    memset(memoryState->base, 0, memoryState->size);
    memory = memoryState->base;
    region = memoryState->regions;
    /* Each region takes consecutive slices of the buffer for its file[] slots. */
    switch (state) {
    case 0:
        region->file[0] = memory;
        memory += 0xA9000;
        region->file[1] = memory;
        memory += 0x3C000;
        region->file[2] = memory;
        memory += 0x3000;
        region->file[3] = memory;
        region->memoryType = 2;
        region++;
        memory += 0x19800;
        region->file[0] = memory;
        memory += 0x6C000;
        region->file[1] = memory;
        memory += 0x3C000;
        region->file[2] = memory;
        memory += 0x3000;
        region->file[3] = memory;
        memory += 0x18000;
        region->file[4] = memory;
        memory += 0x32000;
        region->file[5] = memory;
        region->memoryType = 1;
        break;
    case 1:
        for (i = 0; i < 2; i++, region++) {
            region->file[0] = memory;
            memory += 0x60000;
            region->file[1] = memory;
            memory += 0x22000;
            region->file[2] = memory;
            memory += 0x3000;
            region->file[3] = memory;
            memory += 0x40000;
            region->memoryType = 2;
        }
        break;
    case MENU_MODEL_MEMORY_MAIN_MENU: {
        region->file[0] = memory;
        memory += 0xA4800;
        region->file[1] = memory;
        memory += 0x40800;
        region->file[2] = memory;
        memory += 0x3000;
        region->file[4] = memory;
        memory += 0x40000;
        region->memoryType = 1;
        region->file[5] = memory;
        memory += 0x2000;
        region++;
        for (i = 0; i < 5; i++) {
            region->file[0] = memory;
            memory += 0x20000;
            region->file[1] = memory;
            memory += 0x14000;
            region->file[2] = memory;
            memory += 0x8000;
            region->file[3] = memory;
            memory += 0x10000;
            region->memoryType = 3;
            region++;
        }
        region->file[3] = memory;
        region->memoryType = 4;
        break;
    }
    case MENU_MODEL_MEMORY_AGWS:
        for (i = 0; i < 10; i++) {
            unsigned char *nextMemory;
            region->file[0] = memory;
            memory += 0x20000;
            region->file[1] = memory;
            memory += 0x14000;
            region->file[2] = memory;
            memory += 0x8000;
            region->file[3] = memory;
            nextMemory = memory + 0x10000;
            region->memoryType = 3;
            region++;
            memory = nextMemory;
        }
        region->file[0] = memory;
        memory += 0xA0000;
        region->file[1] = memory;
        memory += 0x41000;
        region->file[2] = memory;
        region->memoryType = 2;
        region++;
        memory += 0x3000;
        region->file[3] = memory;
        region->memoryType = 4;
        break;
    case MENU_MODEL_MEMORY_TRIPLE_UNIT:
        for (i = 0; i < 3; i++) {
            region->file[0] = memory;
            memory += 0xA4800;
            region->file[1] = memory;
            memory += 0x40800;
            region->file[2] = memory;
            memory += 0x3000;
            region->file[4] = memory;
            memory += 0x40000;
            region->file[5] = memory;
            region->memoryType = 1;
            region++;
            memory += 0x2000;
        }
        region->file[3] = memory;
        region->memoryType = 4;
        break;
    case MENU_MODEL_MEMORY_SHOP:
        region->file[0] = memory;
        memory += 0xA0000;
        region->file[1] = memory;
        memory += 0x41000;
        region->file[2] = memory;
        region->memoryType = 2;
        region++;
        memory += 0x3000;
        region->file[3] = memory;
        region->memoryType = 4;
        break;
    }
}

/* Returns the first free region of the given memory type, or 0. resourceId is unused. */
MenuModelResourceAccess *x1_MenuModelMemoryGet(unsigned short resourceId, int memoryType) {
    int i;

    (void)resourceId;
    for (i = 0; i < MENU_MODEL_REGION_COUNT; i++) {
        if ((x1_MenuModelMemoryState.regions[i].status == 0) &&
            (x1_MenuModelMemoryState.regions[i].memoryType == memoryType)) {
            return &x1_MenuModelMemoryState.regions[i];
        }
    }
    return 0;
}

void x1_MenuModelMemoryInit(void *base, int size) {
    memset(&x1_MenuModelMemoryState, 0, sizeof(x1_MenuModelMemoryState));
    x1_MenuModelMemoryState.base = base;
    x1_MenuModelMemoryState.size = size;
    x1_MenuModelMemoryState.state = MENU_MODEL_MEMORY_NONE;
}

/* Clears the request queue and the active resource handles. */
void x1_MenuModelResourceInit(void) {
    int i;
    MenuModelResourceStateBuffer *state;

    state = &x1_MenuModelResourceState;
    for (i = 0; i < MENU_MODEL_REGION_COUNT; i++) {
        state->requests[i].result = 0;
        state->requests[i].resourceId = 0;
        state->requests[i].loadParam = 0;
    }
    state->resource = 0;
    state->motionHandle = 0;
    state->resetWord = 0;
    menuModelTwinCount = 0;
}

/* Returns 1 when the memory state supports the menu motion pack, otherwise 0. */
int x1_MenuModelMenuMotionCheck(void) {
    if ((x1_MenuModelMemoryState.state >= MENU_MODEL_MEMORY_MAIN_MENU) &&
        ((x1_MenuModelMemoryState.state < MENU_MODEL_MEMORY_TRIPLE_UNIT + 1) ||
         (x1_MenuModelMemoryState.state == MENU_MODEL_MEMORY_SHOP))) {
        return 1;
    }
    return 0;
}

/* Returns the menu motion handle when the pack is loaded in a supporting state, else 0. */
MenuModelResourceAccess *x1_MenuModelMenuMotionGet(void) {
    MenuModelResourceAccess *handle;

    handle = 0;
    if ((x1_MenuModelMenuMotionCheck() == 1) && (x1_MenuModelFlag & MENU_MODEL_FLAG_MOTION_LOADED)) {
        handle = x1_MenuModelResourceState.motionHandle;
    }
    return handle;
}

/*
 * Cancels the load in progress, frees its region and reports failure (-1)
 * to the first queued request's result word.
 */
void x1_MenuModelResourceCancel(void) {
    MenuModelResourceAccess *resource;
    MenuModelResourceAccess **result;

    if (x1_MenuLoadSync()) {
        x1_MenuLoadCancel();
        resource = x1_MenuModelResourceState.resource;
        if (resource != 0) {
            resource->status = 0;
        }
        result = x1_MenuModelResourceState.requests[0].result;
        x1_MenuModelResourceState.resource = 0;
        menuModelTwinCount = 0;
        if (result != 0) {
            *result = MENU_MODEL_RESOURCE_FAILED;
        }
        x1_MenuModelResourceState.requests[0].result = 0;
        x1_MenuModelResourceState.requests[0].resourceId = 0;
        x1_MenuModelResourceState.requests[0].loadParam = 0;
    }
}

/*
 * Cancels the queued requests and weapon regions of a unit's resources.
 * The weapon region cleanup is skipped when skipWeaponRegionCleanup is set.
 */
void x1_MenuModelResourceCancel3(MenuModelUnit *unit) {
    int resourceIds[4];
    int resourceCount;
    int i;
    int j;

    if (unit == 0) {
        return;
    }
    resourceIds[0] = unit->resourceId;
    resourceCount = 1;
    for (i = 0; i < 3; i++) {
        MenuModelUnit *weapon = unit->weapon[i];
        if (weapon != 0) {
            resourceIds[resourceCount++] = weapon->resourceId;
        }
    }
    for (j = 0; j < resourceCount; j++) {
        int resourceId = resourceIds[j];
        for (i = 1; i < 16; i++) {
            if (x1_MenuModelResourceState.requests[i].resourceId == resourceId) {
                MenuModelResourceAccess **result = x1_MenuModelResourceState.requests[i].result;
                x1_MenuModelResourceState.requests[i].resourceId = 0;
                if (result != 0) {
                    *result = MENU_MODEL_RESOURCE_FAILED;
                }
                x1_MenuModelResourceState.requests[i].result = 0;
                x1_MenuModelResourceState.requests[i].loadParam = 0;
            }
        }
    }
    if (unit->skipWeaponRegionCleanup == 0) {
        for (i = 0; i < 3; i++) {
            if (unit->weapon[i] != 0) {
                for (j = 0; j < 16; j++) {
                    if (x1_MenuModelMemoryState.regions[j].resourceId == unit->weapon[i]->resourceId) {
                        x1_MenuModelMemoryState.regions[j].status = 0;
                        x1_MenuModelMemoryState.regions[j].resourceId = 0;
                        break;
                    }
                }
            }
        }
    }
}

void x1_MenuModelResourceCancel2(MenuModelUnit *unit) {
    x1_MenuModelResourceCancel();
    x1_MenuModelResourceCancel3(unit);
}

/*
 * Loads the files of one resource into its region, chosen by resourceMode.
 * For a weapon task, the weapon motion is loaded when its name is found.
 */
void x1_MenuModelResourceLoad(int resourceId, MenuModelResourceAccess *buffers, int resourceMode,
                           MenuModelUnit *weaponTask) {
    char fileName[0x80];
    unsigned int motionPackageOffset;

    if ((resourceId & MENU_MODEL_MOTION_ID_FLAG) != 0) {
        MenuModelLoadFile(x1_MenuFileNameGet(resourceId & 0x7FFFU, 3), buffers->file[3]);
        return;
    }

    switch (resourceMode) {
    case 1:
        MenuModelLoadFile(x1_MenuFileNameGet((short)resourceId, 4), buffers->file[4]);
        MenuModelLoadFile(x1_MenuFileNameGet((short)resourceId, 5), buffers->file[5]);
        /* fall through */
    case 2:
        if (x1_MenuModelMenuMotionCheck() == 0) {
            MenuModelLoadFile(x1_MenuFileNameGet((short)resourceId, 3), buffers->file[3]);
        }
        break;
    case 3: break;
    default: return;
    }
    MenuModelLoadFile(x1_MenuFileNameGet((short)resourceId, 0), buffers->file[0]);
    MenuModelLoadFile(x1_MenuFileNameGet((short)resourceId, 1), buffers->file[1]);
    MenuModelLoadFile(x1_MenuFileNameGet((short)resourceId, 2), buffers->file[2]);

    motionPackageOffset = (unsigned int)resourceId - 0x3007U;
    if (motionPackageOffset < 4U) {
        MenuModelLoadFile(x1_wpMeqpMotionPath, buffers->file[3]);
    }

    {
        MenuModelUnit *unit;
        MenuUnitOrg *unitData;
        unsigned int weaponIndex;
        signed char savedCharacter;
        short savedWeaponResource;
        unsigned short modelId;
        int hasMotionName;

        if (weaponTask == 0) {
            return;
        }
        weaponIndex = weaponTask->weaponIndex;
        if (weaponTask->weaponId <= 0x45) {
            return;
        }
        unit = weaponTask->owner;
        if (unit == 0) {
            return;
        }
        unitData = unit->org;
        modelId = unit->modelId;
        if (unitData == 0) {
            return;
        }
        savedCharacter = unitData->weaponMount[weaponIndex];
        savedWeaponResource = unitData->weapon[weaponIndex];
        unitData->weapon[weaponIndex] = weaponTask->weaponId;
        unitData->weaponMount[weaponIndex] = weaponTask->characterId;
        hasMotionName = X1_OVERLAY_CALL(1, x1_dataMotNameGetMenu)(fileName, modelId, weaponIndex);
        unitData->weapon[weaponIndex] = savedWeaponResource;
        unitData->weaponMount[weaponIndex] = savedCharacter;
        if ((hasMotionName != 0) && (fileName[0] != '\0')) {
            MenuModelLoadFile(fileName, buffers->file[3]);
            weaponTask->resourceLoaded = 1;
            return;
        }
    }
}

/* Per-frame step of the resource queue: completes the active load, then starts the next one. */
void x1_MenuModelResourceMain(void) {
    int memoryTypes[5] = {1, 1, 2, 3, 2};
    MenuModelResourceStateBuffer *activeState;
    unsigned int resourceClass = 0;
    unsigned short resourceId;
    int i;

    if (x1_MenuModelFlag & MENU_MODEL_FLAG_BREAK) {
        x1_MenuModelResourceCancel();
        x1_MenuModelResourceInit();
        return;
    }
    if (x1_MenuLoadSync() != 0) {
        return;
    }
    /* Completes the load in progress and hands its handle to the requester. */
    if (x1_MenuModelResourceState.resource != 0) {
        MenuModelResourceAccess *resource;
        MenuModelResourceAccess **result;
        unsigned short completedResourceId;
        x1_MenuModelResourceState.resource->status = 1;
        MenuModelTwinsRegister();
        resource = x1_MenuModelResourceState.resource;
        completedResourceId = x1_MenuModelResourceState.requests[0].resourceId;
        resource->resourceId = completedResourceId;
        if (completedResourceId & MENU_MODEL_MOTION_ID_FLAG) {
            x1_MenuModelFlag |= MENU_MODEL_FLAG_MOTION_LOADED;
        }
        result = x1_MenuModelResourceState.requests[0].result;
        x1_MenuModelResourceState.requests[0].result = 0;
        *result = resource;
        x1_MenuModelResourceState.resource = 0;
    }
    /* Moves the first queued request into slot 0 when the slot is empty, immediately completing
     * any already-resident cache hits in the same tick instead of burning a logic frame per hit. */
    for (;;) {
        if (x1_MenuModelResourceState.requests[0].result == 0) {
            for (i = 1; i < MENU_MODEL_REGION_COUNT; i++) {
                if (x1_MenuModelResourceState.requests[i].result != 0) {
                    x1_MenuModelResourceState.requests[0].result = x1_MenuModelResourceState.requests[i].result;
                    x1_MenuModelResourceState.requests[0].loadParam = x1_MenuModelResourceState.requests[i].loadParam;
                    x1_MenuModelResourceState.requests[0].resourceId = x1_MenuModelResourceState.requests[i].resourceId;
                    x1_MenuModelResourceState.requests[i].loadParam = 0;
                    x1_MenuModelResourceState.requests[i].result = 0;
                    x1_MenuModelResourceState.requests[i].resourceId = 0;
                    break;
                }
            }
        }
        if (x1_MenuModelResourceState.requests[0].result == 0) {
            return;
        }
        activeState = &x1_MenuModelResourceState;
        resourceId = x1_MenuModelResourceState.requests[0].resourceId;
        if (resourceId & MENU_MODEL_MOTION_ID_FLAG) {
            activeState->resource = x1_MenuModelMemoryGet(resourceId, MENU_MODEL_MEMORY_TYPE_MOTION);
        } else {
            resourceClass = resourceId >> 12;
            activeState->resource = x1_MenuModelMemoryGet(resourceId, memoryTypes[resourceClass]);
        }
        if (x1_MenuModelResourceState.resource == 0) {
            MenuModelResourceAccess **result = x1_MenuModelResourceState.requests[0].result;

            x1_MenuModelResourceState.requests[0].resourceId = 0;
            *result = MENU_MODEL_RESOURCE_FAILED;
            x1_MenuModelResourceState.requests[0].result = 0;
            x1_MenuModelResourceState.requests[0].loadParam = 0;
            return;
        }
        if (x1_MenuModelResourceState.resource->status == 1 &&
            x1_MenuModelResourceState.resource->resourceId == resourceId) {
            MenuModelResourceAccess *resource = x1_MenuModelResourceState.resource;
            MenuModelResourceAccess **result = x1_MenuModelResourceState.requests[0].result;

            if (resourceId & MENU_MODEL_MOTION_ID_FLAG) {
                x1_MenuModelFlag |= MENU_MODEL_FLAG_MOTION_LOADED;
            }
            x1_MenuModelResourceState.requests[0].result = 0;
            *result = resource;
            x1_MenuModelResourceState.resource = 0;
            continue;
        }
        x1_MenuModelResourceState.resource->status = 0;
        x1_MenuModelResourceLoad(resourceId, x1_MenuModelResourceState.resource, memoryTypes[resourceClass],
                                 x1_MenuModelResourceState.requests[0].loadParam);
        return;
    }
}

/* Queues a request in the first free slot after the active one; drops it when none is free. */
void x1_MenuModelResourceRequest(MenuModelResourceAccess **result, unsigned short resourceId, MenuModelUnit *loadParam) {
    int i;

    for (i = 1; i < MENU_MODEL_REGION_COUNT; i++) {
        if (x1_MenuModelResourceState.requests[i].result == 0) {
            x1_MenuModelResourceState.requests[i].result = result;
            x1_MenuModelResourceState.requests[i].resourceId = resourceId;
            x1_MenuModelResourceState.requests[i].loadParam = loadParam;
            return;
        }
    }
}

/* Requests the menu motion pack for the current memory state, unless it is already loaded. */
void x1_MenuModelMenuMotionLoad(void) {
    MenuModelResourceAccess **motionHandle;
    unsigned short motionId;

    motionHandle = &x1_MenuModelResourceState.motionHandle;
    motionId = 0;
    if (x1_MenuModelFlag & MENU_MODEL_FLAG_MOTION_LOADED) {
        return;
    }
    switch (x1_MenuModelMemoryState.state) {
    case MENU_MODEL_MEMORY_MAIN_MENU: motionId = 0x8001; break;
    case MENU_MODEL_MEMORY_AGWS: motionId = 0xA100; break;
    case MENU_MODEL_MEMORY_TRIPLE_UNIT: motionId = 0x8001; break;
    case MENU_MODEL_MEMORY_SHOP: motionId = 0xA100; break;
    }
    if (motionId == 0) {
        return;
    }
    x1_MenuModelResourceRequest(motionHandle, motionId, 0);
}

/* How far the draws of an interface anchor lie from where the original's picture puts them, in
 * drawing units, for a camera window in the coordinates of the wide picture (x1_frame.c): the
 * extension of the picture for the middle, less the reach of the edge anchors for the left and
 * more for the right, 0 on a picture of the original's shape. */
extern int x1_frame_anchor_shift(int anchor);

/* Sets the camera window and mode of the unit's sub window. It changes nothing that the next
 * pass reads, so a draw run applies it again for the picture. */
static void MenuModelSubWindowApply(MenuModelUnit *unit) {
    MenuModelSubWindowAccess *subWindow = unit->subWindow;
    Actor *x1_actor = unit->x1_actor;

    /* The camera window is in the coordinates of the wide picture: the sub window lies inside a
     * window of its owner's anchor, so it moves as far as that anchor moves the window. A
     * window without a size stays empty. */
    int shift = x1_frame_anchor_shift(subWindow->anchor);

    if (subWindow->x == 0 && subWindow->y == 0 && subWindow->width == 0 && subWindow->height == 0) {
        shift = 0;
    }
    x1_xglCameraSetWindow(subWindow->camera, subWindow->x + shift, subWindow->y, subWindow->width + shift,
                          subWindow->height);
    if (subWindow->camera != 0) {
        /* Refresh screenScale/screenOffset/viewMatrix immediately so the scissor window and
         * projection stay in sync on the same frame (both logic passes and >30 FPS draw runs). */
        x1_xglCameraMove(subWindow->camera);
    }
    x1_nmlModelUseSubWindow(subWindow->studioId, subWindow->mode);
    if (subWindow->mode == 1) {
        x1_actor->windowId = subWindow->studioId;
    } else {
        x1_actor->windowId = 0;
    }
}

/* Applies the unit's sub window: closes it when flagged, otherwise sets its camera window and mode. */
static void MenuModelSubWindowMainSub(MenuModelUnit *unit) {
    MenuModelSubWindowAccess *subWindow;

    subWindow = unit->subWindow;
    if (x1_MenuModelFlag & MENU_MODEL_FLAG_BREAK) {
        subWindow->closeFlag = -1;
    }
    if (subWindow->closeFlag != 0) {
        if (subWindow->closeFlag == 0xFFU) {
            x1_nmlModelUseSubWindow(subWindow->studioId, 0);
            unit->subWindow = 0;
            return;
        }
    }
    MenuModelSubWindowApply(unit);
}

void x1_MenuModelSubWindowMain(MenuModelUnit *unit) {
    if (unit->subWindow != 0) {
        MenuModelSubWindowMainSub(unit);
    }
}

/* Marks the unit's sub window for closing and applies it at once. */
void x1_MenuModelSubWindowBreak(MenuModelUnit *unit) {
    MenuModelSubWindowAccess *subWindow;

    subWindow = unit->subWindow;
    if (subWindow != 0) {
        subWindow->closeFlag = -1;
        MenuModelSubWindowMainSub(unit);
    }
}

/* Attaches a sub window on studioId to the unit, with its own camera. Does nothing for studioId 0 or a unit without an
 * actor. */
void x1_MenuModelSubWindowSet(MenuModelUnit *unit, int studioId, int mode) {
    MenuModelSubWindowAccess *subWindow;
    StudioCamera *camera;
    Actor *x1_actor;

    x1_actor = unit->x1_actor;
    if (studioId == 0) {
        return;
    }
    if (x1_actor == 0) {
        return;
    }
    subWindow = &x1_MenuModelSubWindow[studioId - 1];
    unit->subWindow = subWindow;
    subWindow->closeFlag = 0;
    subWindow->anchor = (unsigned char)x1_frame_anchor();
    subWindow->studioId = studioId;
    subWindow->mode = mode;
    x1_xglStudioChange(studioId);
    camera = x1_xglStudioGetCamera2(0);
    subWindow->camera = camera;
    x1_xglCameraInit(camera);
    x1_xglCameraSetWindow(camera, 0, 0, 0, 0);
    camera->state = camera->active = 1;
    /* Seed screen->projection from resolution on creation so the first MenuModelSubWindowApply
     * computes a valid guard band and frustum immediately. */
    x1_xglCameraMove(camera);
    x1_nmlModelUseSubWindow(studioId, mode);
    if (mode == 1) {
        x1_nmlModelSetWindow(studioId);
    }
    x1_xglStudioChange(0);
}

void x1_MenuModelSubWindowinit(void) {
    memset(x1_MenuModelSubWindow, 0, sizeof(x1_MenuModelSubWindow));
}

/*
 * Disposes the actor in actorSlot when it is in use, then clears the resource
 * in resourceSlot unless mode is 1.
 */
static void ActorAndResourceDispose(Actor **actorSlot, MenuModelResourceAccess **resourceSlot, int mode) {
    Actor *x1_actor;
    Actor *disposedActor;
    MenuModelResourceAccess *resource;
    MenuModelResourceAccess *clearedResource;

    x1_actor = *actorSlot;
    if (x1_actor != 0) {
        if (x1_actor->inUseId != 0) {
            x1_ACT_dispose(x1_actor);
            disposedActor = *actorSlot;
            *actorSlot = 0;
            disposedActor->inUseId = 0;
        } else {
            return;
        }
    }
    if (mode != 1) {
        resource = *resourceSlot;
        if (MenuModelResourceValid(resource)) {
            resource->status = 0;
            clearedResource = *resourceSlot;
            *resourceSlot = 0;
            clearedResource->resourceId = 0;
        }
    }
}

void x1_MenuModelWeaponDispose(MenuModelUnit *weapon) {
    if (weapon != 0) {
        ActorAndResourceDispose(&weapon->x1_actor, &weapon->resource, 2);
    }
}

/* Disposes a unit's weapons, then its body and face actors and their resources. */
void x1_MenuModelUnitDispose(MenuModelUnit *unit) {
    MenuModelUnit *self;
    MenuModelUnit **weaponSlot;
    int weaponIndex;
    Actor **actorSlot;
    MenuModelResourceAccess **resourceSlot;

    self = unit;
    if (self != 0) {
        weaponSlot = &self->weapon[0];
        weaponIndex = MENU_MODEL_WEAPON_COUNT - 1;
        do {
            x1_MenuModelWeaponDispose(*weaponSlot);
            weaponSlot++;
            weaponIndex--;
        } while (weaponIndex >= 0);
        actorSlot = &self->x1_actor;
        resourceSlot = &self->resource;
        ActorAndResourceDispose(&self->actor2, &self->resource2, 1);
        ActorAndResourceDispose(actorSlot, resourceSlot, 0);
    }
}

void x1_MenuModelAlphaDraw(Actor *x1_actor) {
    if (x1_actor->menu.transparency < 1.0f) {
        x1_nmlModelSetTransparency(x1_actor->menu.transparency);
        x1_nmlModelSetToumei(1);
        x1_nmlModelSetZwrite(1);
    }
}

/*
 * Creates the unit's body actor and, for body ids below 0x2000, its face actor.
 * Sets the resources, draw settings, motion, hand and lighting.
 */
void x1_MenuModelUnitActorSet(MenuModelUnit *unit) {
    Actor *x1_actor;
    Actor *face;
    MenuModelResourceAccess *resource;
    MenuModelResourceAccess *motionResource;
    int motion;
    int handMask;
    short actorKind;
    short motionActorKind;
    ActorMenuControl *control;

    unit->x1_actor = x1_ACT_create(-1, unit->resourceId);
    if (unit->x1_actor == 0)
        return;
    x1_actor = unit->x1_actor;
    resource = unit->resource;
    control = &x1_actor->menu;
    memset(control, 0, sizeof(*control));
    x1_actor->drawEnv.flags = 0;
    actorKind = x1_actor->inUseId;
    x1_actor->modelResource = resource->file[0];
    x1_actor->drawEnv.pixelAlpha = MENU_MODEL_PIXEL_ALPHA;
    x1_actor->matrixResource = resource->file[1];
    x1_actor->update = x1_ACT_updateDefault;
    x1_actor->draw = x1_MenuModelAlphaDraw;
    x1_actor->move = resource->file[2];
    x1_actor->drawEnv.renderLevel = 0;
    x1_actor->drawEnv.partAlphaCount = 0;
    x1_actor->drawEnv.cameraCullDistance = 0.0f;
    x1_actor->flags = 0;
    /* Selects the body's animation pack from the actor kind in bits 12-15. */
    switch ((actorKind >> 12) & 0xF) {
    case 0:
        motionResource = x1_MenuModelMenuMotionGet();
        x1_actor->animPackTables[0] = motionResource != 0 ? motionResource->file[3] : resource->file[3];
        break;
    case 2:
        if (actorKind == 0x2201) {
            x1_actor->animPackTables[0] = resource->file[3];
        } else {
            motionResource = x1_MenuModelMenuMotionGet();
            x1_actor->animPackTables[0] = motionResource != 0 ? motionResource->file[3] : resource->file[3];
        }
        break;
    case 4:
        /* The original called dataFpkAdrGet of overlay 1 by its address. The umn (overlay 2)
         * shows these models too: its overlay is smaller and ends below that address, so the
         * call reached the function that the field's overlay 1 had left in overlay memory.
         * The function only adds the offset in the file's header and needs no overlay data, so
         * the port calls it whatever overlay is current. */
        x1_actor->animPackTables[0] = x1_dataFpkAdrGet((struct FpkHeader *)resource->file[3]);
        break;
    }
    motion = 0;
    resource->status |= 2;
    x1_ACT_allocMatrix(x1_actor, -1);
    x1_ACT_setModelWrapper(x1_actor, 0);
    x1_ACT_initMotion(x1_actor);
    motionActorKind = x1_actor->inUseId;
    /* Chooses the initial motion from the character or AGWS table. */
    switch ((motionActorKind >> 12) & 0xF) {
    case 0:
        if (x1_MenuModelMenuMotionGet() != 0 && (unsigned short)(unit->modelId - 1) < MENU_MODEL_CHARACTER_COUNT) {
            signed char characterMotion[MENU_MODEL_CHARACTER_COUNT] = {6, 2, 0, 0, 9, 7, 8, 0, 0, 10, 11};
            motion = characterMotion[unit->modelId - 1];
            if (unit->modelId == 2 && x1_MenuModelMemoryState.state == MENU_MODEL_MEMORY_MAIN_MENU) {
                if (unit->org->weapon[1] != 0) {
                    motion = unit->org->weapon[1] - 17;
                }
            }
        }
        break;
    case 2:
        if (motionActorKind != 0x2201) {
            signed char agwsMotion[MENU_MODEL_AGWS_COUNT] = {0, 1, 2, 3, 0, 4, 0, 5, 0, 6, 7, 0};
            motion = agwsMotion[unit->modelId - MENU_MODEL_AGWS_ID_BASE];
        }
        break;
    case 4: break;
    }
    x1_ACT_setMotion(x1_actor, motion);
    control->initialMotionId = motion;
    /* Creates the face actor, sharing the body's matrix and animation pack. */
    if (x1_actor->inUseId < 0x2000) {
        face = x1_ACT_create(-2, x1_actor->inUseId + 0x10000);
        unit->actor2 = face;
        if (face == 0) {
            x1_MenuModelUnitDispose(unit);
            return;
        }
        face->drawEnv.pixelAlpha = MENU_MODEL_PIXEL_ALPHA;
        face->modelResource = resource->file[4];
        face->drawEnv.flags = 0;
        face->drawEnv.renderLevel = 0;
        face->move = resource->file[5];
        face->drawEnv.partAlphaCount = 0;
        face->drawEnv.cameraCullDistance = 0.0f;
        face->matrixResource = x1_actor->matrixResource;
        face->animPackTables[0] = x1_actor->animPackTables[0];
        x1_ACT_allocMatrix(face, -1);
        x1_ACT_setModelWrapper(face, 0);
        x1_ACT_initMotion(face);
        face->update = x1_ACT_updateDefault;
        face->flags &= ~8;
        x1_ACT_setFace(face, x1_actor, 0);
    }
    if ((x1_actor->inUseId & 0xF000) == 0) {
        handMask = 0;
        switch (x1_actor->inUseId) {
        case 1: handMask = 33; break;
        case 4: handMask = 1; break;
        }
        x1_ACT_setHand(x1_actor, handMask);
    }
    /* Ambient light plus three parallel lights, each with an intensity and a direction. */
    {
        XglLightVector lighting[7] = {
            {.value = {0.245f, 0.245f, 0.245f, 1.0f}},  {.value = {0.8f, 0.74f, 0.65f, 1.0f}},
            {.value = {0.755f, 0.7f, 0.68f, 1.0f}},     {.value = {0.6f, 0.58f, 0.72f, 1.0f}},
            {.value = {0.553f, 0.551f, -0.361f, 1.0f}}, {.value = {-0.562f, 0.23f, -0.795f, 1.0f}},
            {.value = {0.725f, -0.001f, 0.688f, 1.0f}}};
        x1_xglLightIntensityAmbient(&x1_actor->light, &lighting[0].quadword);
        x1_xglLightIntensityParallel(&x1_actor->light, 0, &lighting[1].quadword);
        x1_xglLightDirection(&x1_actor->light, 0, &lighting[4].value);
        x1_xglLightIntensityParallel(&x1_actor->light, 1, &lighting[2].quadword);
        x1_xglLightDirection(&x1_actor->light, 1, &lighting[5].value);
        x1_xglLightIntensityParallel(&x1_actor->light, 2, &lighting[3].quadword);
        x1_xglLightDirection(&x1_actor->light, 2, &lighting[6].value);
    }
    {
        unsigned int actorFlags = x1_actor->flags;
        x1_actor->animation.slot.flags |= 0x100008;
        x1_actor->flags = actorFlags | 0x8000;
        x1_actor->animation.slot.flags |= 0x400000;
    }
}

/*
 * Creates the actor for a weapon, parents its arms to the unit's actor and
 * sets its motion for the weapon id.
 */
void x1_MenuModelWeaponActorSet(MenuModelUnit *unit, MenuModelUnit *weapon) {
    Actor *x1_actor;
    Actor *parent;
    MenuModelResourceAccess *resource;

    if (unit == 0)
        return;
    parent = unit->x1_actor;
    if (parent == 0)
        return;
    x1_actor = x1_ACT_create(-1, weapon->resourceId);
    weapon->x1_actor = x1_actor;
    if (unit->modelId == 7 && weapon->weaponIndex == 1) {
        resource = weapon->owner->weapon[0]->resource;
    } else {
        resource = weapon->resource;
    }
    memset(&x1_actor->menu, 0, sizeof(x1_actor->menu));
    x1_actor->drawEnv.flags = 0;
    x1_actor->modelResource = resource->file[0];
    x1_actor->matrixResource = resource->file[1];
    x1_actor->drawEnv.pixelAlpha = MENU_MODEL_PIXEL_ALPHA;
    x1_actor->flags = 8;
    x1_actor->update = x1_ACT_updateDefault;
    x1_actor->draw = x1_MenuModelAlphaDraw;
    x1_actor->move = resource->file[2];
    x1_actor->drawEnv.renderLevel = 0;
    x1_actor->drawEnv.partAlphaCount = 0;
    x1_actor->drawEnv.cameraCullDistance = 0.0f;
    if ((unsigned int)((unsigned short)x1_actor->inUseId - 0x3007) < 4) {
        x1_actor->animPackTables[0] = resource->file[3];
    } else if ((unsigned short)(unit->modelId - MENU_MODEL_AGWS_ID_BASE) < MENU_MODEL_AGWS_COUNT &&
               (unsigned short)(weapon->weaponId - 70) < 45) {
        /* dataFpkAdrGet whatever overlay is current, as in MenuModelUnitActorSet. */
        x1_actor->animPackTables[0] = x1_dataFpkAdrGet((struct FpkHeader *)resource->file[3]);
    } else {
        x1_actor->animPackTables[0] = 0;
    }
    resource->status |= 2;
    x1_ACT_allocMatrix(x1_actor, -1);
    x1_ACT_setModelWrapper(x1_actor, 0);
    x1_ACT_initMotion(x1_actor);
    if (unit->modelId == 2 && (unsigned short)(weapon->weaponId - 18) < 5) {
        signed char weaponMotion[5] = {0, 0, 1, 2, 3};
        unsigned short weaponId = weapon->weaponId;
        int parentMotion = weaponId - 17;
        x1_ACT_setMotion(x1_actor, weaponMotion[weaponId - 18]);
        x1_ACT_setMotion(parent, parentMotion);
        parent->animation.slot.flags |= 8;
    }
    if ((unsigned short)(unit->modelId - MENU_MODEL_AGWS_ID_BASE) < MENU_MODEL_AGWS_COUNT &&
        (unsigned short)(weapon->weaponId - 70) < 45) {
        if (x1_ACT_animGetData(x1_actor, 4) != 0) {
            x1_ACT_setMotion(x1_actor, 4);
        }
    }
    if (unit->modelId == 7 && weapon->weaponIndex == 1) {
        x1_ACT_setArms(x1_actor, parent, 32, 0);
    } else {
        x1_ACT_setArms(x1_actor, parent, (unsigned short)weapon->characterId, 0);
    }
    x1_actor->flags &= ~8;
}

/* Applies controller 1 input to the unit's rotation and uniform scale while its menu control is enabled. */
void x1_MenuModelControl(MenuModelUnit *unit) {
    Actor *x1_actor = unit->x1_actor;
    AlignedVector4 *rotation = &x1_actor->menu.rotation;
    AlignedVector4 *scale = &x1_actor->menu.scale;
    unsigned short buttons;

    if (x1_actor->menu.enabled) {
        buttons = x1_PadData[0].directions;
        if (buttons & PAD_UP)
            rotation->x -= 0.1f;
        if (buttons & PAD_DOWN)
            rotation->x += 0.1f;
        if (buttons & PAD_LEFT)
            rotation->y -= 0.1f;
        if (buttons & PAD_RIGHT)
            rotation->y += 0.1f;
        if (buttons & PAD_L2) {
            scale->x -= 0.02f;
            if (x1_actor->scale.x <= 0.25f)
                scale->x = 0.25f;
        }
        if (x1_PadData[0].directions & PAD_R2) {
            scale->x += 0.02f;
            if (x1_actor->scale.x >= 0.9799995f)
                scale->x = 0.9799995f;
        }
        scale->y = scale->z = scale->x;
    }
}

/*
 * Applies both controllers' input: with R2 held it changes rotation, with L2
 * held it changes scale. preset selects the scale limit entry.
 */
void x1_MenuModelControl2(MenuModelUnit *unit, int preset) {
    Actor *x1_actor = unit->x1_actor;
    AlignedVector4 *rotation = &x1_actor->menu.rotation;
    AlignedVector4 *scale = &x1_actor->menu.scale;
    MenuModelScaleLimits minimum;
    MenuModelScaleLimits maximum;

    if (x1_actor->menu.enabled) {
        if ((x1_PadData[0].directions & PAD_R2) || (x1_PadData[1].directions & PAD_R2)) {
            if ((x1_PadData[0].directions & PAD_UP) || (x1_PadData[1].directions & PAD_UP)) {
                if (rotation->x >= -0.499999f)
                    rotation->x -= 0.1f;
            }
            if ((x1_PadData[0].directions & PAD_DOWN) || (x1_PadData[1].directions & PAD_DOWN)) {
                if (rotation->x <= 1.0f)
                    rotation->x += 0.1f;
            }
            if ((x1_PadData[0].directions & PAD_LEFT) || (x1_PadData[1].directions & PAD_LEFT))
                rotation->y -= 0.1f;
            if ((x1_PadData[0].directions & PAD_RIGHT) || (x1_PadData[1].directions & PAD_RIGHT))
                rotation->y += 0.1f;
            if (rotation->x > 3.1415927f)
                rotation->x = rotation->x - 3.1415927f + -3.1415927f;
            else if (rotation->x < -3.1415927f)
                rotation->x = rotation->x + 3.1415927f + 3.1415927f;
            if (rotation->y > 3.1415927f)
                rotation->y = rotation->y - 3.1415927f + -3.1415927f;
            else if (rotation->y < -3.1415927f)
                rotation->y = rotation->y + 3.1415927f + 3.1415927f;
        } else if ((x1_PadData[0].directions & PAD_L2) || (x1_PadData[1].directions & PAD_L2)) {
            if ((x1_PadData[0].directions & PAD_UP) || (x1_PadData[1].directions & PAD_UP)) {
                minimum = x1_minimumScaleTable[0];
                scale->x -= 0.02f;
                if (x1_actor->scale.x <= minimum.value[preset])
                    scale->x = minimum.value[preset];
            }
            if ((x1_PadData[0].directions & PAD_DOWN) || (x1_PadData[1].directions & PAD_DOWN)) {
                maximum = x1_maximumScaleTable[0];
                scale->x += 0.02f;
                if (x1_actor->scale.x >= maximum.value[preset])
                    scale->x = maximum.value[preset];
            }
            scale->y = scale->z = scale->x;
        }
    }
}

/* Places the unit's actor from its menu control and prints the rotation and scale values. */
void x1_MenuModelNavelMove(MenuModelUnit *unit) {
    Matrix4 matrix;
    Actor *x1_actor = unit->x1_actor;
    ActorMenuControl *control = &x1_actor->menu;

    x1_actor->rotation = control->rotation;
    x1_actor->scale = control->scale;
    x1_xglMatrixStackUnit();
    x1_xglMatrixStackRotX(x1_actor->rotation.x);
    x1_xglMatrixStackRotY(x1_actor->rotation.y);
    x1_xglMatrixStackScale(&x1_actor->scale.x);
    x1_xglMatrixStackTrans(&control->position.x);
    x1_xglMatrixStackSave(matrix);
    x1_actor->position.x = control->position.x - matrix[3][0];
    x1_actor->position.y = control->position.y - matrix[3][1];
    x1_actor->position.z = control->position.z - matrix[3][2];
    x1_actor->position.w = 1.0f;
    /* VF2 retains position.w; VF2/VF3 and arithmetic flags are scratch here. */
    x1_actor->position = zgs_vec_add_xyz(x1_actor->position, control->offset);
    x1_xglFontDebugPrintf(98, 32, x1_navelRotationXFormat, (double)x1_actor->rotation.x);
    x1_xglFontDebugPrintf(98, 40, x1_navelRotationYFormat, (double)x1_actor->rotation.y);
    x1_xglFontDebugPrintf(98, 48, x1_navelRotationZFormat, (double)x1_actor->rotation.z);
    x1_xglFontDebugPrintf(98, 56, x1_navelScaleXFormat, (double)x1_actor->scale.x);
}

void x1_MenuModelMotionSet(MenuModelUnit *target, unsigned int dataId) {
    Actor *x1_actor;

    x1_actor = target->x1_actor;
    x1_ACT_setMotion(x1_actor, dataId);
    x1_actor->animation.slot.flags |= 8;
}

/* Draw type function: fades the actor in by one step, ending at full opacity. */
void x1_ModelDrawTypeOpen01(Actor *x1_actor) {
    ActorMenuControl *control;
    float progress;

    control = &x1_actor->menu;
    progress = control->transparency + x1_modelDrawOpen01Step;
    control->transparency = progress;
    if (progress >= 1.0f) {
        control->transparency = 1.0f;
        control->drawTypeFunction = 0;
    }
}

/* Draw type function: fades the actor out by one step, ending at fully transparent. */
void x1_ModelDrawTypeClose01(Actor *x1_actor) {
    ActorMenuControl *control;
    float progress;

    control = &x1_actor->menu;
    progress = control->transparency - x1_modelDrawClose01Step;
    control->transparency = progress;
    if (progress <= 0.0f) {
        control->transparency = 0.0f;
        control->drawTypeFunction = 0;
    }
}

/* Draw type function: fades the actor out by one step, ending at the minimum opacity. */
void x1_ModelDrawTypeClose02(Actor *x1_actor) {
    ActorMenuControl *control;
    float minProgress;
    float progress;

    control = &x1_actor->menu;
    minProgress = x1_modelDrawClose02MinProgress;
    progress = control->transparency - x1_modelDrawClose02Step;
    control->transparency = progress;
    if (progress <= minProgress) {
        control->transparency = minProgress;
        control->drawTypeFunction = 0;
    }
}

/*
 * Applies a draw type: SHOW and HIDE set the transparency directly, the fade
 * types install a per-frame draw type function.
 */
static void MenuModelDrawTypeSet(Actor *x1_actor, int drawType) {
    ActorMenuControl *control;

    if (x1_actor == 0) {
        return;
    }
    control = &x1_actor->menu;
    switch (drawType) {
    case MENU_MODEL_DRAW_SHOW: control->transparency = 1.0f; break;
    case MENU_MODEL_DRAW_HIDE: control->transparency = 0.0f; break;
    case MENU_MODEL_DRAW_FADE_IN: control->drawTypeFunction = x1_ModelDrawTypeOpen01; break;
    case MENU_MODEL_DRAW_FADE_OUT: control->drawTypeFunction = x1_ModelDrawTypeClose01; break;
    case MENU_MODEL_DRAW_FADE_OUT_PARTIAL: control->drawTypeFunction = x1_ModelDrawTypeClose02; break;
    }
}

/* Applies drawType to the weapon in weaponIndex, when it has an actor. */
void x1_MenuModelWeaponOpen(MenuModelUnit *unit, int drawType, int weaponIndex) {
    Actor *x1_actor;
    MenuModelUnit *weapon;

    if (unit != 0) {
        weapon = unit->weapon[weaponIndex];
        if (weapon != 0) {
            x1_actor = weapon->x1_actor;
            if (x1_actor != 0) {
                MenuModelDrawTypeSet(x1_actor, drawType);
            }
        }
    }
}

/* Applies drawType to the unit's actor and to each of its weapons. */
void x1_MenuModelUnitOpen(MenuModelUnit *unit, int drawType) {
    int weaponIndex;

    MenuModelDrawTypeSet(unit->x1_actor, drawType);
    for (weaponIndex = 0; weaponIndex < MENU_MODEL_WEAPON_COUNT; weaponIndex++) {
        x1_MenuModelWeaponOpen(unit, drawType, weaponIndex);
    }
}

void x1_MenuModelDrawTypeMain(MenuModelUnit *context) {
    Actor *x1_actor;

    x1_actor = context->x1_actor;
    if (x1_actor != 0) {
        if (x1_actor->menu.drawTypeFunction != 0) {
            x1_actor->menu.drawTypeFunction(x1_actor);
        }
    }
}

static void MenuModelUpdateMotion(Actor *x1_actor);

/* Per-frame task of a weapon: waits for its resource, spawns its actor, then runs it until it ends. */
static int tskMenuModelWeaponTaskMain(XglTaskPrefix *task) {
    MenuModelUnit *weapon;
    Actor *x1_actor;
    MenuModelUnit *unit;
    MenuModelResourceAccess *resource;

    /* A weapon draws with its unit's actor: a draw run has nothing of its own to do. */
    if (x1_StepDrawRun) {
        return 0;
    }
    weapon = MenuModelRecord(task);
    x1_actor = weapon->x1_actor;
    resource = weapon->resource;
    if (x1_MenuModelFlag & MENU_MODEL_FLAG_BREAK) {
        weapon->taskPhase = MENU_MODEL_PHASE_END;
    }
    unit = weapon->owner;
    if (unit == 0) {
        weapon->taskPhase = MENU_MODEL_PHASE_END;
    } else if (unit->modelId == 7 && weapon->weaponIndex == 1) {
        if (unit->weapon[0] == 0) {
            weapon->taskPhase = MENU_MODEL_PHASE_END;
        } else {
            resource = unit->weapon[0]->resource;
        }
    }
    /* END releases the weapon and resets its slot with CreateInit. */
    switch (weapon->taskPhase) {
    case MENU_MODEL_PHASE_INIT:
        weapon->extFuncFlag = 0;
        weapon->taskPhase = MENU_MODEL_PHASE_WAIT_RESOURCE;
        /* fall through */
    case MENU_MODEL_PHASE_WAIT_RESOURCE:
        if (resource != 0) {
            if (resource == MENU_MODEL_RESOURCE_FAILED) {
                weapon->taskPhase = MENU_MODEL_PHASE_END;
            } else if (unit->x1_actor != 0 && unit->x1_actor->menu.transparency == 1.0f) {
                weapon->taskPhase = MENU_MODEL_PHASE_SPAWN;
            }
        }
        break;
    case MENU_MODEL_PHASE_SPAWN:
        x1_MenuModelWeaponActorSet(unit, weapon);
        x1_MenuModelWeaponOpen(weapon->owner, MENU_MODEL_DRAW_FADE_IN, weapon->weaponIndex);
        weapon->taskPhase = MENU_MODEL_PHASE_RUN;
        weapon->active = 1;
        break;
    case MENU_MODEL_PHASE_RUN: break;
    case MENU_MODEL_PHASE_END:
        x1_MenuModelResourceCancel3(weapon);
        x1_MenuModelWeaponDispose(weapon);
        if (weapon->result != 0) {
            *weapon->result = 0;
        }
        x1_xglTaskWaitRemove(task);
        CreateInit(weapon);
        weapon->task = 0;
        return 0;
    }
    if (weapon->extFunc1 != 0) {
        weapon->extFunc1(weapon, weapon->extFunc2);
    }
    if (x1_actor != 0) {
        x1_MenuModelDrawTypeMain(weapon);
        if (weapon->resourceLoaded != 0) {
            MenuModelUpdateMotion(x1_actor);
        }
    }
    return 0;
}

/* The transparency of each unit's actor before the last pass moved it: the picture shows the
 * fade from it to the transparency after (main/step_loop.h). */
static float menuModelTransparencyFrom[MENU_MODEL_TASK_COUNT];

/* The extra functions of the characters and formation pages (menu_para_pt_rate_get.c). */
void x1_MenuCharModelMain(MenuModelUnit *unit, void *argument);
void x1_MenuBattleModelMain(MenuModelUnit *unit, void *argument);
/* The extra function of the A.G.W.S. page (menu_agws_para_set.c). */
void x1_MenuAgwsModelMain(MenuModelUnit *unit, void *context);

/*
 * The motion update of a menu model's actor in a pass. A pass's picture shows a part of its
 * logic frame (x1_StepDrawReached), so the pose is produced for that part, as the field's
 * actors are posed for the piece that starts a logic frame.
 */
static void MenuModelUpdateMotion(Actor *x1_actor) {
    if (x1_StepDrawReached < 1.0f) {
        const ZstepPiece piece = x1_Step;
        const float since = x1_StepSince;

        x1_Step.dt = x1_StepDrawReached;
        x1_StepSince = x1_StepDrawReached;
        x1_ACT_updateMotion(x1_actor);
        x1_Step = piece;
        x1_StepSince = since;
    } else {
        x1_ACT_updateMotion(x1_actor);
    }
}

/* Draws a unit's actor again as the last pass left it, the fade at the part reached. Changes no
 * state: the transparency is put back after the draw. */
static void MenuModelDrawAgain(MenuModelUnit *unit) {
    Actor *x1_actor = unit->x1_actor;
    ActorMenuControl *control;
    float logical;

    if (unit->taskPhase != MENU_MODEL_PHASE_RUN || x1_actor == 0 || x1_actor->menu.enabled == 0) {
        return;
    }
    control = &x1_actor->menu;
    x1_xglStudioChange(0);
    x1_xglStudioGetCamera2(0)->active = 1;
    if (unit->subWindow != 0) {
        x1_StepShownAgain(&unit->subWindow->x);
        x1_StepShownAgain(&unit->subWindow->y);
        x1_StepShownAgain(&unit->subWindow->width);
        x1_StepShownAgain(&unit->subWindow->height);
        MenuModelSubWindowApply(unit);
    }
    /* The actor takes the control's pose again: the extra functions above moved the control to
     * the part reached, and the pass's own copy is the one of its last moment. */
    x1_MenuModelNavelMove(unit);
    logical = control->transparency;
    control->transparency = x1_StepBetweenF(menuModelTransparencyFrom[unit - menuModelRecords], logical, x1_StepDrawReached);
    {
        /* The pose of the part of the logic frame that this picture shows. */
        const ZstepPiece piece = x1_Step;
        const float since = x1_StepSince;

        x1_Step.dt = x1_StepFrameDt;
        x1_Step.tick = 0;
        x1_StepSince = x1_StepFrameDt;
        x1_ACT_stepMotionActor(x1_actor, x1_StepDrawReached);
        x1_Step = piece;
        x1_StepSince = since;
    }
    x1_ACT_modelDraw(x1_actor);
    control->transparency = logical;
}

/*
 * Per-frame task of a unit: waits for its resource, spawns its actor, then
 * updates and draws it. END tears down the unit and its weapons.
 */
static int tskMenuModelTaskMain(XglTaskPrefix *task) {
    MenuModelUnit *unit;
    Actor *x1_actor;
    ActorMenuControl *control;
    MenuModelUnit **weaponSlot;
    DoublewordAlignedVector4 zero;
    int remainingWeapons;
    int terminatingPhase;
    MenuModelResourceAccess *resource;

    unit = MenuModelRecord(task);
    if (x1_StepDrawRun) {
        /* The models of the characters, formation and A.G.W.S. pages are placed by their extra
         * functions, which in a draw run place them where the picture has reached and change
         * nothing else. The other pages' extra functions are logic alone and stay out. */
        if (unit->taskPhase == MENU_MODEL_PHASE_RUN &&
            (unit->extFunc1 == x1_MenuCharModelMain || unit->extFunc1 == x1_MenuBattleModelMain ||
             unit->extFunc1 == x1_MenuAgwsModelMain)) {
            unit->extFunc1(unit, unit->extFunc2);
        }
        MenuModelDrawAgain(unit);
        return 0;
    }
    x1_actor = unit->x1_actor;
    resource = unit->resource;
    if (x1_MenuModelFlag & MENU_MODEL_FLAG_BREAK) {
        unit->taskPhase = MENU_MODEL_PHASE_END;
    }
    switch (unit->taskPhase) {
    case MENU_MODEL_PHASE_INIT:
        unit->extFuncFlag = 0;
        unit->taskPhase = MENU_MODEL_PHASE_WAIT_RESOURCE;
        /* fall through */
    case MENU_MODEL_PHASE_WAIT_RESOURCE:
        if (resource != 0) {
            if (resource == MENU_MODEL_RESOURCE_FAILED) {
                unit->taskPhase = MENU_MODEL_PHASE_END;
            } else {
                unit->taskPhase = MENU_MODEL_PHASE_SPAWN;
            }
        }
        break;
    case MENU_MODEL_PHASE_SPAWN:
        x1_MenuModelUnitActorSet(unit);
        unit->taskPhase = MENU_MODEL_PHASE_RUN;
        break;
    case MENU_MODEL_PHASE_RUN: break;
    case MENU_MODEL_PHASE_END:
        x1_MenuModelSubWindowBreak(unit);
        x1_MenuModelResourceCancel3(unit);
        x1_MenuModelUnitDispose(unit);
        if (unit->result != 0) {
            *unit->result = 0;
        }
        terminatingPhase = -1;
        weaponSlot = unit->weapon;
        for (remainingWeapons = MENU_MODEL_WEAPON_COUNT - 1; remainingWeapons >= 0; remainingWeapons--) {
            if (*weaponSlot != 0) {
                (*weaponSlot)->taskPhase = terminatingPhase;
                tskMenuModelWeaponTaskMain((*weaponSlot)->task);
            }
            weaponSlot++;
        }
        x1_xglTaskWaitRemove(task);
        CreateInit(unit);
        unit->task = 0;
        return 0;
    }
    if (unit->extFunc1 != 0) {
        unit->extFunc1(unit, unit->extFunc2);
    }
    if (x1_actor != 0) {
        control = &x1_actor->menu;
        x1_xglStudioChange(0);
        x1_xglStudioGetCamera2(0)->active = 1;
        /* While the control is disabled, the transforms are reset to their default values. */
        if (control->enabled == 0) {
            memset(&zero, 0, sizeof(zero));
            zero.w = 1.0f;
            {
                DoublewordAlignedVector4 one = {1.0f, 1.0f, 1.0f, 1.0f};
                x1_actor->position = zero;
                x1_actor->rotation = zero;
                x1_actor->scale = one;
                control->transparency = 0.0f;
                control->offset = zero;
                control->rotation = zero;
                control->scale = one;
            }
        }
        menuModelTransparencyFrom[unit - menuModelRecords] = control->transparency;
        if (control->enabled != 0) {
            x1_MenuModelSubWindowMain(unit);
            x1_MenuModelNavelMove(unit);
            x1_MenuModelDrawTypeMain(unit);
        }
        MenuModelUpdateMotion(x1_actor);
        if (x1_StepDrawReached < 1.0f) {
            /* The fade at the part reached, the logical value kept for the next pass. */
            float logical = control->transparency;

            control->transparency = x1_StepBetweenF(menuModelTransparencyFrom[unit - menuModelRecords], logical,
                                                    x1_StepDrawReached);
            x1_ACT_modelDraw(x1_actor);
            control->transparency = logical;
        } else {
            x1_ACT_modelDraw(x1_actor);
        }
        if (control->enabled == 0) {
            control->enabled = 1;
            control->position = x1_actor->globalPosition;
            unit->active = 1;
        }
    }
    return 0;
}

/* Cancels the unit's pending resource requests and moves it to its end phase. */
void x1_MenuModelUnitBreak(MenuModelUnit *unit) {
    if (unit != 0) {
        x1_MenuModelResourceCancel2(unit);
        unit->taskPhase = MENU_MODEL_PHASE_END;
    }
}

/* Resets a unit's task state, actor, resource and weapon slots to their initial values. */
static void CreateInit(MenuModelUnit *unit) {
    int weaponIndex;

    unit->taskPhase = MENU_MODEL_PHASE_INIT;
    unit->active = 0;
    unit->extFunc1 = 0;
    unit->extFunc2 = 0;
    unit->org = 0;
    unit->subWindow = 0;
    unit->x1_actor = 0;
    unit->resource = 0;
    unit->actor2 = 0;
    unit->resource2 = 0;
    unit->skipWeaponRegionCleanup = 0;
    unit->owner = 0;
    unit->weaponIndex = 0;
    unit->resourceLoaded = 0;
    unit->result = 0;
    for (weaponIndex = MENU_MODEL_WEAPON_COUNT - 1; weaponIndex >= 0; weaponIndex--) {
        unit->weapon[weaponIndex] = 0;
    }
}

/*
 * Creates the weapon task for weaponIndex from the unit's weapon data, replacing
 * an existing weapon whose object id changed. Returns the new task, or 0.
 */
MenuModelUnit *x1_MenuModelWeaponCreate(MenuModelUnit *unit, MenuModelUnit **result, int weaponIndex) {
    MenuModelUnit *weapon;

    if (unit == 0) {
        return 0;
    }
    if (unit->org == 0) {
        return 0;
    }
    if ((unsigned int)weaponIndex >= MENU_MODEL_WEAPON_COUNT) {
        return 0;
    }
    if (unit->weapon[weaponIndex] != 0) {
        MenuModelUnit *oldWeapon = unit->weapon[weaponIndex];

        if (oldWeapon->weaponId == unit->org->weapon[weaponIndex]) {
            return 0;
        }
        x1_MenuModelResourceCancel2(oldWeapon);
        x1_MenuModelWeaponDispose(unit->weapon[weaponIndex]);
        unit->weapon[weaponIndex]->taskPhase = MENU_MODEL_PHASE_END;
        unit->weapon[weaponIndex] = 0;
        if (unit->org->weapon[weaponIndex] == 0) {
            return 0;
        }
    } else {
        if (unit->org->weapon[weaponIndex] == 0) {
            return 0;
        }
    }

    /* Resource 0x13 creates no weapon task; it only sets the unit's motion to 2. */
    if (unit->org->weapon[weaponIndex] == 0x13) {
        Actor *x1_actor = unit->x1_actor;

        x1_ACT_setMotion(x1_actor, 2);
        x1_actor->animation.slot.flags |= 8;
        return 0;
    }

    weapon = MenuModelTaskEntry(tskMenuModelWeaponTaskMain);
    if (weapon == 0) {
        return 0;
    }

    CreateInit(weapon);
    weapon->weaponIndex = weaponIndex;
    weapon->characterId = unit->org->weaponMount[weaponIndex];
    weapon->weaponId = unit->org->weapon[weaponIndex];
    weapon->weaponId = x1_MenuRWeaponCheck(weapon->weaponId, (unsigned short)weapon->characterId);
    weapon->resourceId = X1_OVERLAY_CALL(1, x1_dataWidGet)(weapon->weaponId);
    if ((weapon->resourceId & 0xFF) == 0) {
        weapon->taskPhase = MENU_MODEL_PHASE_END;
        return 0;
    }

    unit->weapon[weaponIndex] = weapon;
    weapon->owner = unit;
    if (result != 0) {
        weapon->result = result;
        *result = weapon;
    }

    /* For unit 7, weapon 1 shares weapon 0's resource: weapon 0 creates it and this one returns. */
    if (unit->modelId == 7 && weapon->weaponIndex == 1) {
        return weapon;
    }
    x1_MenuModelResourceRequest(&weapon->resource, weapon->resourceId, weapon);
    if (unit->modelId == 7 && weapon->weaponIndex == 0) {
        short savedWeaponResource;
        savedWeaponResource = unit->org->weapon[1];
        unit->org->weapon[1] = unit->org->weapon[0];
        x1_MenuModelWeaponCreate(unit, result, 1);
        unit->org->weapon[1] = savedWeaponResource;
    }
    return weapon;
}

/*
 * Creates a unit task for modelId and requests its resource. The resource id
 * comes from the model id, the memory state or fixed tables. When result is
 * not null, *result receives the unit.
 */
void x1_MenuModelCreate(MenuModelUnit **result, int modelId) {
    MenuModelUnit *unit;

    if (modelId == 0)
        return;
    unit = MenuModelTaskEntry(tskMenuModelTaskMain);
    if (unit == 0)
        return;
    CreateInit(unit);
    unit->modelId = modelId;
    switch (modelId) {
    case 11: unit->resourceId = 0x120; break;
    case 2:
        if (x1_MenuScenarioNoGet() < 10)
            unit->resourceId = 14;
        else
            unit->resourceId = modelId;
        break;
    default:
        if (x1_MenuModelMemoryState.state >= MENU_MODEL_MEMORY_MAIN_MENU) {
            unit->resourceId = X1_OVERLAY_CALL(1, x1_dataCidGet)(modelId);
        } else if ((unsigned int)(modelId - 34) < 29) {
            unit->resourceId = guno_eid_tbl[modelId - 34];
        } else {
            switch (modelId) {
            case 3: unit->resourceId = 1; break;
            case 29: unit->resourceId = 0x2201; break;
            }
        }
        break;
    }
    if (x1_MenuModelMemoryState.state >= MENU_MODEL_MEMORY_MAIN_MENU && modelId < 33)
        unit->org = (MenuUnitOrg *)X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(modelId);
    if (result != 0) {
        unit->result = result;
        *result = unit;
    }
    x1_MenuModelResourceRequest(&unit->resource, unit->resourceId, 0);
}

void x1_MenuModelExtFuncSet(MenuModelUnit *unit, void (*extFunc1)(MenuModelUnit *, void *), void *extFunc2) {
    if (unit != 0) {
        unit->extFunc2 = extFunc2;
        unit->extFunc1 = extFunc1;
        unit->extFuncFlag = 0;
    }
}

Actor *x1_MenuModelWeaponActorGet(MenuModelUnit *unit, int weaponIndex) {
    Actor *x1_actor;
    MenuModelUnit *weapon;

    x1_actor = 0;
    if (unit != 0) {
        weapon = unit->weapon[weaponIndex];
        if (weapon != 0) {
            x1_actor = weapon->x1_actor;
        }
    }
    return x1_actor;
}

void x1_MenuModelMain(void) {
    if ((x1_MenuModelFlag & MENU_MODEL_FLAG_BREAK) == 0) {
        x1_frame_set_cinema(0);
    }
    x1_MenuModelResourceMain();
    x1_xglTaskExecute(x1_MenuModelTask);
}

/* Breaks every menu model: runs one step with the break flag set, then resets the resource queue and sub windows. */
void x1_MenuModelAllBreak(void) {
    x1_MenuModelFlag |= MENU_MODEL_FLAG_BREAK;
    x1_MenuModelMain();
    x1_MenuModelFlag &= ~MENU_MODEL_FLAG_BREAK;
    x1_MenuModelResourceInit();
    x1_MenuModelSubWindowinit();
}

/* Aligns pool to 16 bytes, builds the menu task list in it and returns the first byte after it. */
void *x1_MenuModelInit(void *pool) {
    pool = (unsigned char *)pool + (-(uintptr_t)pool & 0xF);
    memset(menuModelRecords, 0, sizeof(menuModelRecords));
    x1_MenuModelTask = pool;
    x1_MenuModelFlag = 0;
    pool = x1_xglTaskInitial(pool, MENU_MODEL_TASK_COUNT, 0);
    x1_MenuModelResourceInit();
    x1_MenuModelSubWindowinit();
    return pool;
}

/*
 * Draws the depth clear of the model pass. The original sent a TEST_2 write and one sprite
 * over the whole picture, from (-0.5, -0.5) to (511.5, 479.5) of the drawing area: TEST_2
 * 0x32001 turns the alpha test on with NEVER, lets a failing pixel write its depth only
 * (AFAIL ZB_ONLY) and tests depth with ALWAYS, and both corners carry depth 0, so the
 * sprite sets the depth of every pixel to the farthest value without touching the color.
 */
static void MenuModelZClearDraw(void *user) {
    ZrFrame *frame = x1_screen_frame();
    ZrState state;
    Zr2dVertex corners[2];

    (void)user;
    if (frame == 0) {
        return;
    }
    x1_frame_set_cinema(0);
    zr_state_default(&state);
    state.alpha_test = ZR_ATEST_NEVER;
    state.alpha_fail = ZR_AFAIL_DEPTH_ONLY;
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 1;
    zr_2d_set_state(frame, &state);
    x1_screen_vertex(&corners[0], 0x6FF8, 0x71F8, 0, 0, 0.0f, 0.0f);
    x1_screen_vertex(&corners[1], 0x8FF8, 0x8DF8, 0, 0, 0.0f, 0.0f);
    corners[0].fog = 0;
    corners[1].fog = 0;
    /* The clear writes no colour and has no shape: it covers the whole of a wide picture. */
    x1_frame_anchor_apply(ZR_ANCHOR_FILL);
    zr_2d_sprite(frame, corners);
    x1_frame_anchor_apply(x1_frame_anchor());
}

/* Queues the depth clear as direct data of mode 1, where the original queued its packet. */
void x1_MenuModelDirectSendZClear(void) {
    x1_nmlModelDirectDraw(1, MenuModelZClearDraw, 0);
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const char x1_navelRotationXFormat[16] = "rot : x=%f";

const char x1_navelRotationYFormat[16] = "    : y=%f";

const char x1_navelRotationZFormat[16] = "    : z=%f";

const char x1_navelScaleXFormat[16] = "scl :   %f";

const MenuModelScaleLimits x1_minimumScaleTable[1] = {{.value = {0.80000001192092896f, 0.72500002384185791f}}};

const MenuModelScaleLimits x1_maximumScaleTable[1] = {{.value = {2.0f, 1.0f}}};

/*
 * Whether every active task of the menu's task lists can run as a draw run. Only the menu
 * model tasks can: a unit draws its actor again, a weapon draws with its unit. A unit that is
 * ending or that closes a sub window, and every task of the menu's own list, make a draw run
 * unsafe.
 */
int x1_MenuTasksDrawable(void) {
    XglTaskPrefix *task;

    if (x1_MenuTask != 0 && x1_MenuTask->active_head != 0) {
        return 0;
    }
    if (x1_MenuModelTask == 0) {
        return 1;
    }
    if (x1_MenuModelFlag & MENU_MODEL_FLAG_BREAK) {
        return 0;
    }
    for (task = x1_MenuModelTask->active_head; task != 0; task = task->next) {
        MenuModelUnit *unit;

        if (task->callback != tskMenuModelTaskMain && task->callback != tskMenuModelWeaponTaskMain) {
            return 0;
        }
        unit = MenuModelRecord(task);
        /* A unit's extra function is its page's logic: a draw run does not call it and draws
         * the actor as the last pass left it. */
        if (unit == 0 || unit->taskPhase == MENU_MODEL_PHASE_END) {
            return 0;
        }
        if (task->callback == tskMenuModelTaskMain && unit->subWindow != 0 && unit->subWindow->closeFlag != 0) {
            return 0;
        }
    }
    return 1;
}
