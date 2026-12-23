#ifndef INCLUDE_MAIN_INIT_UWAMONO_SYS_H
#define INCLUDE_MAIN_INIT_UWAMONO_SYS_H

#include "shared.h"

/* MapUnitRecord.flags */
enum {
    MAP_UNIT_NO_DRAW = 0x4,            /* the model is not drawn */
    MAP_UNIT_ACTIVE = 0x10000,         /* the slot is live: updated and collidable */
    MAP_UNIT_LANDED = 0x80000,         /* a falling unit has come to rest (CheckUwamonoHeight) */
    MAP_UNIT_BROKEN = 0x20000,         /* a breakable that has been destroyed */
    MAP_UNIT_SELECTABLE = 0x40000,     /* currently a valid shoot/aim target */
    MAP_UNIT_HIDDEN = 0x100000,        /* excluded from collision (the unit it stands in for is inactive) */
    MAP_UNIT_ITEM_BOX = 0x8000000,     /* an item box, opened with CIRCLE (game.c checkItemBox) */
    MAP_UNIT_ITEM_SYMBOL = 0x10000000, /* an item symbol */
    MAP_UNIT_SAVE_SYMBOL = 0x20000000, /* save point symbol */
    MAP_UNIT_SHOP_SYMBOL = 0x40000000  /* shop symbol */
};

/* MapUnitRecord.serial / resource id ranges. */
#define UWAMONO_SERIAL_RESOURCE_BASE 0x1000           /* below: map parts index; above: resource id */
#define UWAMONO_ID_SPECIAL_FIRST 0x7000               /* ids 0x7000..0x7013 take no resource load */
#define UWAMONO_ID_COLLISION UWAMONO_ID_SPECIAL_FIRST /* collision box unit */
#define UWAMONO_ID_RESIDENT_FIRST 0x7001              /* first of the 14 resident muobj resources */
#define UWAMONO_RESIDENT_COUNT 14
#define UWAMONO_ID_SYMBOL_FIRST 0x7005 /* treasure, save and shop objects */
#define UWAMONO_ID_SYMBOL_COUNT 3U
#define UWAMONO_ID_SOUND 0x7012 /* sound emitter unit */
#define UWAMONO_ID_SPECIAL_COUNT 0x14U

/* Entries of KowareKind_t, indexed by a breakable part's kindIndex. */
#define KOWARE_KIND_COUNT 127

/* UwamonoMapUnitState.kindIndex / mapType: what an InitUwamono unit is. */
enum {
    UWAMONO_TYPE_DOOR = 1,
    UWAMONO_TYPE_KOWARE = 2, /* breakable map part */
    UWAMONO_TYPE_TRAP = 3,
    UWAMONO_TYPE_ITEM_BOX = 4,
    UWAMONO_TYPE_ITEM_SYMBOL = 5,
    UWAMONO_TYPE_SAVE_SYMBOL = 6,
    UWAMONO_TYPE_SHOP_SYMBOL = 7,
    UWAMONO_TYPE_EVS_SYMBOL = 8,
    UWAMONO_TYPE_RET_SYMBOL = 9,
    UWAMONO_TYPE_SPECIAL_SYMBOL = 10,
    UWAMONO_TYPE_DRILL = 20
};

/* Collision shape of a unit (state byte, crossType, KowareKind shape). */
enum { UWAMONO_SHAPE_CIRCLE = 1, UWAMONO_SHAPE_BOX = 2 };

/* One entry of KowareKind_t: the shape, the collision size, the material of the break sound
 * and the break effect of a kind of breakable part. A table of the game's data. */
typedef struct UwamonoKowareKind {
    signed char shape;
    unsigned char unmodeled_01[0xf];
    DoublewordAlignedVector4 dimensions; /* +0x10 */
    signed char material;                /* +0x20 */
    unsigned char unmodeled_21[3];
    int effectNo; /* +0x24 */
    unsigned long long unmodeled_28;
} UwamonoKowareKind;

extern UwamonoKowareKind x1_KowareKind_t[KOWARE_KIND_COUNT];

/* One row of the item table of the boxes and symbols (data\karakama\itembox.dat), indexed by
 * UwamonoWork.itemNo: a sum of money, or count items of a category. chance is the box's chance
 * in the Driller Game. */
typedef struct ItemBoxEntry {
    signed char category;
    unsigned char index;
    signed char count;
    signed char chance;
    int money;
} ItemBoxEntry;

/* The names of the event items (data\karakama\evtitem.dat), 0x80 bytes each, numbered from 1. */
#define EVT_ITEM_COUNT 255
#define EVT_ITEM_NAME_SIZE 0x80

extern ItemBoxEntry x1_ItemBoxTbl[ITEM_BOX_COUNT];
extern char x1_EvtItemTbl[EVT_ITEM_COUNT * EVT_ITEM_NAME_SIZE];

/* The resident models and texture sets of the map objects (InitUwamonoSys), by id - 0x7001. */
extern void *x1_uwares_tbl[UWAMONO_RESIDENT_COUNT];
extern void *x1_xtxres_tbl[UWAMONO_RESIDENT_COUNT];

struct Actor;
struct MapUnitRecord;

/* Functions and data used by other translation units. */
void x1_InitUwamonoSys(void);
struct MapUnitRecord *x1_Unit_CreateUwamono(int index, int resourceId);
struct MapUnitRecord *x1_CreateUwamono(float x, float y, float z, float rotationY, int resourceId);
struct MapUnitRecord *x1_CreateKowaremono(short resourceId, short kindIndex);
void x1_InitUwamono(struct MapUnitRecord *unit);
void x1_MAP_LoadUwamonoResource(struct MapUnitRecord *unit, int resourceId);
void x1_GetPartsPos(struct MapUnitRecord *unit);
void x1_GetPartsSize(struct MapUnitRecord *unit);
void x1_SetHideObject(struct MapUnitRecord *created);
void x1_CreateUwamonoCommon(struct MapUnitRecord *unit);
void x1_UwamonoCommonFunc(struct MapUnitRecord *unit);
void x1_ClearUwamonoEffect(struct MapUnitRecord *unit);
void x1_DrawActiveCursol(struct MapUnitRecord *unit);
void x1_SetUwaWind(struct MapUnitRecord *unit);
void x1_UwamonoBrokenSe(struct MapUnitRecord *unit);
signed char x1_GetUwamonoSignal(struct MapUnitRecord *unit);
void x1_SendBrokenSignal(struct MapUnitRecord *unit);
int x1_CheckBrokenMapUnit(struct MapUnitRecord *unit);
void x1_GameStateRestoreKoware(void);
void x1_SetMapUwamono(void);
void x1_ResetShootSys(void);
/* PORT: a loaded save placed the player here (game.c), until the scene changes. */
void x1_KowareLoadedAt(const Vector4 *position);
void x1_UnlockMapUnit(void);
int x1_CheckNearMapUnit(void);
void x1_ShootMapUnit(void);
void x1_UwamonoBgmFadeOut(void);
void x1_DrawRadar(void);

int x1_HitCheckMapUnit(struct Actor *x1_actor);
int x1_HitCheckMapUnitWithNyuru(struct Actor *x1_actor);
int x1_HitCheckMapUnitReverse(struct Actor *x1_actor);
int x1_HitCheckMapUnitAt(struct Actor *x1_actor, struct MapUnitRecord *unit);
unsigned int x1_HitCheckMapUnitPosAt(struct Actor *x1_actor, struct MapUnitRecord *unit);
int x1_HitCheckMapUnitPos(const Vector4 *position);
int x1_HitCheckMapUnitPosSize(const Vector4 *position, float radius);
int x1_HitCheckMapUnitPosReverse(Vector4 *position);
int x1_HitCheckBoxTest(struct Actor *x1_actor, struct MapUnitRecord *unit);
int x1_NyuruBox(struct Actor *x1_actor, struct MapUnitRecord *unit, int mode);
int x1_CrossPointUwamono(const Vector4 *position, const Vector4 *previous, float radius, Vector4 *result);
int x1_CrossCheckMapUnit(Vector4 *from, Vector4 *to);
int x1_CrossCheckMapUnitAim(Vector4 *from, struct MapUnitRecord *aim);
int x1_CrossCheckActor(struct Actor *source, const Vector4 *to);

#endif /* INCLUDE_MAIN_INIT_UWAMONO_SYS_H */
