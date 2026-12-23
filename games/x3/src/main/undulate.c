#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "shared.h"
#include "vu0_macro.h"
#include "engine/zgs_vec.h"
#include "main/undulate.h"
#include "x3_original_defect.h"

#include "main/elevator.h"
/* Result of mapCheckSubHeightCheck: no hit, a hit nearer the origin height than the best so far, or the first hit. */
#define MAP_HIT_NONE 0
#define MAP_HIT_NEARER 1
#define MAP_HIT_FIRST 2

/* Clip flags of mapPointOutsideTriangle: an edge value above zero (bits 0, 2 and 4 of a clip judgement). */
#define MAP_CLIP_OUTSIDE 0x15

/* The layouts of the block file entries keep their size. */
_Static_assert(sizeof(MapRecord) == 0x10, "MapRecord is 16 bytes in the file");
_Static_assert(sizeof(MapRecordKind) == 8, "a kind table row is 8 bytes in the file");
_Static_assert(offsetof(MapFixupEntryData, records) == 0x10, "mesh entry records start at +0x10");
_Static_assert(offsetof(MapSweepEntryData, records) == 0x20, "keep-off entry records start at +0x20");
_Static_assert(offsetof(MapMovingFloorData, movedPosition) == 0x50, "moved position of a moving floor at +0x50");
_Static_assert(offsetof(MapMovingFloorData, records) == 0x60, "moving floor records start at +0x60");

/* The work areas the original kept at the start of the scratchpad: the record set of a probe whose request names none
 * (mapCollisionObjectInit) and the probe request and record set that mapProbeScratchMove runs. Each one is only used
 * for the length of one probe. */
static MapRecordSet mapDefaultRecordSet;
static MapCollisionObject mapScratchMoveProbe;
static MapRecordSet mapScratchMoveRecordSet;

extern MapCollisionObject x3_gMapSoundAreaObject;
extern unsigned char x3_gKeepOffFlags[];
extern s32 x3_gCameraAreaMask;

void x3_keepOffSetAll(void);
void x3_slopeResetAll(void);
void x3_cameraAreaMaskSetAll(void);
void x3_mapFloorLightInit(void);
void x3_mapSoundAreaInit(void);
f32 x3_MMathCalcLength(const Vector4 *vector);
void x3_slopeApplyPush(Vector4 *dst, Vector4 *src, unsigned int index);
int x3_elevatorTestActive(int elevatorIndex);
int x3_elevatorTestExitOpen(int elevatorIndex);
int x3_elevatorTestMoving(int elevatorIndex);
/* The elevator code writes x, y and z of the position or the step of the elevator and leaves w alone. */
void x3_elevatorModelPositionWords(int elevatorIndex, Vector4 *out);
void x3_elevatorStepWords(int elevatorIndex, Vector4 *out);

f32 x3_UnduCheck(Vector4 *position, const Vector4 *delta, MapCollisionObject *object);
f32 x3_UnduCheckSub(MapRecordSet *triangleSet, MapRecord *candidateTriangle);
f32 x3_mapRecordPlaneDistance(const MapRecordSet *triangleSet, const MapRecord *candidateTriangle);
int x3_mapCheckSubHeightCheck(MapRecordSet *triangleSet, MapRecord *candidateTriangle, float height);
void x3_mapCheckAll(MapRecordSet *owner);
void x3_UnduCheckSubCrossCheck(MapRecordSet *set, MapCollisionObject *object, MapRecord *record);
void x3_mapPushOriginOutOfRecordEdges(MapRecordSet *set, MapCollisionObject *object, MapRecord *record);
int x3_mapCheckGridCells(MapRecordSet *set, int flag);
f32 x3_mapEdgeClosestPoint(Vector4 *segmentStart, Vector4 *segmentEnd, Vector4 *point, Vector4 *closestOffset);

/* Resets the sound area object and binds it to the first entry of group type 0x700, the sound area mesh (keep id -1).
 */
void x3_mapSoundAreaInit(void) {
    x3_mapCollisionObjectInit(&x3_gMapSoundAreaObject);
    x3_gMapSoundAreaObject.bits = 0x4800;
    x3_gMapSoundAreaObject.block = x3_mapRecordGroupFind(0x700, -1);
}

/* Binds the sound area object to the group 0x700 entry with keep id probeIndex. */
void x3_mapSoundAreaSelect(s32 probeIndex) {
    MapRecordGroup *probeGroup;

    probeGroup = x3_mapRecordGroupFind(0x700, probeIndex);
    x3_gMapSoundAreaObject.block = probeGroup;
}

/* Probes the sound area object at position: on a hit writes the distance to outDistance and returns the hit kind + 1,
 * else -1. */
s32 x3_mapSoundAreaProbe(Vector4 *position, f32 *outDistance) {
    f32 distance;
    u8 hitKind;

    if (x3_gMapSoundAreaObject.block != 0) {
        distance = x3_UnduCheck(position, 0, &x3_gMapSoundAreaObject);
        if (distance != MAP_HEIGHT_NONE) {
            hitKind = x3_gMapSoundAreaObject.kind;
            *outDistance = distance;
            return hitKind + 1;
        }
    }
    return -1;
}

/* Kind of the last hit of the sound area object, or -9999 when it has no block. */
s32 x3_mapSoundAreaHitKind(void) {
    if (x3_gMapSoundAreaObject.block == 0) {
        return -9999;
    }
    return (u8)x3_gMapSoundAreaObject.kind;
}

/* Active-flag byte of flagNumber in gKeepOffFlags. The original read the byte at any number, here a number outside the
 * 32 flags gives 0. */
u8 x3_undulateFlagQuery(s32 flagNumber) {
    if (flagNumber < 0 || flagNumber >= MAP_KEEP_OFF_COUNT) {
        /* B6: a keep-off flag number outside 0..31 (a block keep id of 0 or above 32) read memory beside the flag bytes
         */
        X3_ORIGINAL_DEFECT(B6, "keep-off flag number out of range");
        return 0;
    }
    return x3_gKeepOffFlags[flagNumber];
}

/* Bit 0 (the active bit) of the active-flag byte of flagNumber. */
s32 x3_undulateFlagActive(s32 flagNumber) {
    if (flagNumber < 0 || flagNumber >= MAP_KEEP_OFF_COUNT) {
        /* B6: a keep-off flag number outside 0..31 read memory beside the flag bytes */
        X3_ORIGINAL_DEFECT(B6, "keep-off flag number out of range");
        return 0;
    }
    return x3_gKeepOffFlags[flagNumber] & 1;
}

/* Nonzero when bit bitIndex of gCameraAreaMask is set. */
s32 x3_undulateMaskTestBit(s32 bitIndex) {
    if (bitIndex < 0 || bitIndex >= 32) {
        /* B6: a camera area bit number outside 0..31 shifted by the width of the mask */
        X3_ORIGINAL_DEFECT(B6, "camera area bit number out of range");
        return 0;
    }
    return x3_gCameraAreaMask & (1u << bitIndex);
}

/*
 * The side of point p against the line from a to b, seen from above:
 * (p.x * a.z + a.x * b.z + b.x * p.z) - (p.z * a.x + a.z * b.x + b.z * p.x), each sum of three products added from
 * left to right. Zero on the line. This is what the vector unit's multiply-accumulate sequence gave the original.
 */
static float mapEdgeSide(const Vector4 *p, const Vector4 *a, const Vector4 *b) {
    float positive = p->x * a->z + a->x * b->z + b->x * p->z;
    float negative = p->z * a->x + a->z * b->x + b->z * p->x;

    return positive - negative;
}

/*
 * The three edge values of the triangle vertex0, vertex1, vertex2 for point: edgePlanes[0] for the edge from vertex0
 * to vertex1, [1] from vertex1 to vertex2, [2] from vertex2 to vertex0. Values 1 and 2 are added to zero, as the
 * original moved them into place with a sum with its zero register. edgePlanes[3] receives point->x, which the
 * original's result register held in that lane. The original took the triangle and the point from vector registers
 * the caller had loaded, here they are arguments.
 */
void x3_mapTriangleEdgePlanes(float edgePlanes[4], const Vector4 *vertex0, const Vector4 *vertex1,
                              const Vector4 *vertex2, const Vector4 *point) {
    float edge0 = mapEdgeSide(point, vertex0, vertex1);
    float edge1 = mapEdgeSide(point, vertex1, vertex2);
    float edge2 = mapEdgeSide(point, vertex2, vertex0);

    edgePlanes[0] = edge0;
    edgePlanes[1] = 0.0f + edge1;
    edgePlanes[2] = 0.0f + edge2;
    edgePlanes[3] = point->x;
}

/* Stores the three edge values of the triangle for point (mapTriangleEdgePlanes) into edgePlanes. */
void x3_mapStoreEdgePlanes(float edgePlanes[4], const Vector4 *vertex0, const Vector4 *vertex1, const Vector4 *vertex2,
                           const Vector4 *point) {
    x3_mapTriangleEdgePlanes(edgePlanes, vertex0, vertex1, vertex2, point);
}

/*
 * Clip flags of the point against the triangle: the edge values judged against zero, keeping bits 0, 2 and 4 (an
 * edge value above zero). Nonzero when the point is outside.
 */
int x3_mapPointOutsideTriangle(const Vector4 *point, const Vector4 *vertex0, const Vector4 *vertex1,
                               const Vector4 *vertex2) {
    float edgePlanes[4];

    x3_mapTriangleEdgePlanes(edgePlanes, vertex0, vertex1, vertex2, point);
    return (int)(zgs_vec_clip_judgement(zgs_vec_make(edgePlanes[0], edgePlanes[1], edgePlanes[2], 0.0f), 0.0f) &
                 MAP_CLIP_OUTSIDE);
}

/*
 * Height of the plane through point with the plane vector normal at the x and z of origin:
 * ((point.x - origin.x) * normal.x + (point.z - origin.z) * normal.z) + point.y.
 */
f32 x3_mapPlaneDistance(const Vector4 *origin, const Vector4 *point, const Vector4 *normal) {
    f32 deltaX = point->x - origin->x;
    f32 deltaZ = point->z - origin->z;
    f32 sum = deltaX * normal->x + deltaZ * normal->z;

    return sum + point->y;
}

/* The grid index (group 0x0F00): its header sits at +0x04 of the group. The two tables hold block offsets, the three
 * last words count from the header. */
typedef struct MapGridIndexHeader {
    unsigned int meshCount;     /* +0x00 */
    unsigned int meshTable;     /* +0x04: block offset of meshCount block offsets of the indexed triangle arrays */
    unsigned int gridTable;     /* +0x08: block offset of meshCount block offsets of the top grids */
    unsigned int recordsOffset; /* +0x0C: the grid records, from the header */
    unsigned int listsOffset;   /* +0x10: the triangle lists, from the header */
    unsigned int dataOffset;    /* +0x14: the cell data, from the header, also the end of the grid records */
} MapGridIndexHeader;

typedef struct MapGridRecord {
    unsigned int cellsOffset;   /* +0x00 */
    unsigned int entriesOffset; /* +0x04 */
    float minX;                 /* +0x08 */
    float minZ;                 /* +0x0C */
    unsigned char unmodeled_10[8];
    float scaleX;         /* +0x18: the inverse of the cell size after the relocation */
    float scaleZ;         /* +0x1C */
    unsigned short width; /* +0x20 */
    unsigned short depth; /* +0x22 */
    unsigned char unmodeled_24[0x0C];
} MapGridRecord;

_Static_assert(sizeof(MapGridIndexHeader) == 0x18, "the grid index header is 6 words");
_Static_assert(sizeof(MapGridRecord) == 0x30, "a grid record is 0x30 bytes");

/* The block of the map, as mapFixupBlockRelocate installed it. */
static MapFixupBlock *mapCurrentBlock;

/*
 * The entries of the groups of a block. The original replaced the offsets of the loaded block by addresses in place and
 * the group tables held the addresses of the entries inside the file. An address does not fit the 32-bit words of the
 * file here, so the file keeps its offsets and the host objects that the rest of the game holds live in an index: one
 * object per distinct entry of the file (an entry may belong to several groups) and, group after group, the pointer of
 * each entry of the group in file order. An entry of a group that has nothing to relocate (the marker table, the camera
 * path table) is its address in the file.
 *
 * The index is built from the file alone, which nothing else changes, so it can be built again whenever it is missing.
 * The indexes of a few blocks are kept so that the objects a block handed out stay valid while another block is
 * current, as the addresses inside a loaded file did. A block whose file is loaded again (its flags without
 * MAP_BLOCK_FIXED_UP) gets a new index.
 */
typedef struct MapBlockGroup {
    unsigned short type;
    unsigned char entryCount;
    unsigned char relocated;
    void **entries;
} MapBlockGroup;

typedef struct MapBlockIndex {
    const MapFixupBlock *block;
    MapBlockGroup *groups;
    void **slots;
    MapFixupEntry *meshes;
    MapSweepBlock *sweeps;
    MapMovingFloor *floors;
    MapGridIndexHeader *grid; /* the grid index of the block, 0 when it has none */
} MapBlockIndex;

#define MAP_BLOCK_INDEX_COUNT 4

static MapBlockIndex mapBlockIndices[MAP_BLOCK_INDEX_COUNT];
static int mapBlockIndexNext;

/* The tables of the first group of each kind of the block that was fixed up last, and the grid index. */
static MapSweepBlock **mapSweepBlocks;
static unsigned int mapSweepBlockCount;
static MapFixupEntry **mapCameraAreas;
static unsigned int mapCameraAreaCount;
static MapMovingFloor **mapMovingFloors;
static unsigned int mapMovingFloorCount;
static MapGridIndexHeader *mapGridIndex;
static const unsigned char *mapGridBlock; /* the block that holds mapGridIndex */

/* Camera area bit mask, set by the camxid native (undulateFlags.c). */
s32 x3_gCameraAreaMask;

static const MapFixupGroup *mapBlockGroup(const MapFixupBlock *block, int groupIndex) {
    return (const MapFixupGroup *)((const unsigned char *)block + block->groupOffsets[groupIndex]);
}

/* The address of a block offset. The original added the block address to every offset, zero included. */
static void *mapBlockAt(const MapFixupBlock *block, unsigned int offset) {
    return (unsigned char *)block + offset;
}

/* The keep id of an entry, a mesh object or an entry of the file: both have it in the second halfword. */
static unsigned short mapEntryKeepId(const void *entry) {
    return ((const unsigned short *)entry)[1];
}

static void mapBlockIndexRelease(MapBlockIndex *index) {
    free(index->groups);
    free(index->slots);
    free(index->meshes);
    free(index->sweeps);
    free(index->floors);
    memset(index, 0, sizeof(*index));
}

/* Builds the index of a block whose flags are MAP_BLOCK_VALID or MAP_BLOCK_LOADED; 0 when out of memory. */
static MapBlockIndex *mapBlockIndexBuild(const MapFixupBlock *block) {
    MapBlockIndex *index = 0;
    const MapFixupGroup *group;
    MapBlockGroup *out;
    size_t slotCount = 0;
    size_t slot = 0;
    size_t meshCount = 0;
    size_t sweepCount = 0;
    size_t floorCount = 0;
    size_t search;
    int groupIndex;
    int entryIndex;

    for (search = 0; search < MAP_BLOCK_INDEX_COUNT; search++) {
        if (mapBlockIndices[search].block == block) {
            index = &mapBlockIndices[search];
            break;
        }
    }
    if (index == 0) {
        index = &mapBlockIndices[mapBlockIndexNext];
        mapBlockIndexNext = (mapBlockIndexNext + 1) % MAP_BLOCK_INDEX_COUNT;
    }
    mapBlockIndexRelease(index);

    for (groupIndex = 0; groupIndex < block->groupCount; groupIndex++) {
        group = mapBlockGroup(block, groupIndex);
        if (group->groupType != MAP_GROUP_GRID_INDEX) {
            slotCount += group->entryCount;
        }
    }
    index->groups = calloc(block->groupCount != 0 ? block->groupCount : 1, sizeof(*index->groups));
    index->slots = calloc(slotCount != 0 ? slotCount : 1, sizeof(*index->slots));
    index->meshes = calloc(slotCount != 0 ? slotCount : 1, sizeof(*index->meshes));
    index->sweeps = calloc(slotCount != 0 ? slotCount : 1, sizeof(*index->sweeps));
    index->floors = calloc(slotCount != 0 ? slotCount : 1, sizeof(*index->floors));
    if (index->groups == 0 || index->slots == 0 || index->meshes == 0 || index->sweeps == 0 || index->floors == 0) {
        mapBlockIndexRelease(index);
        return 0;
    }
    for (groupIndex = 0; groupIndex < block->groupCount; groupIndex++) {
        unsigned int type;

        group = mapBlockGroup(block, groupIndex);
        type = group->groupType;
        out = &index->groups[groupIndex];
        out->type = group->groupType;
        out->relocated = group->relocated;
        if (type == MAP_GROUP_GRID_INDEX) {
            index->grid = (MapGridIndexHeader *)&group->entryOffsets[0];
            continue;
        }
        out->entryCount = group->entryCount;
        out->entries = index->slots + slot;
        slot += group->entryCount;
        for (entryIndex = 0; entryIndex < group->entryCount; entryIndex++) {
            unsigned char *data = mapBlockAt(block, group->entryOffsets[entryIndex]);

            if ((type & 0xFF00) == MAP_GROUP_KEEP_OFF) {
                const MapSweepEntryData *file = (const MapSweepEntryData *)data;
                MapSweepBlock *sweep = 0;

                for (search = 0; search < sweepCount; search++) {
                    if (index->sweeps[search].records == (MapRecord *)file->records) {
                        sweep = &index->sweeps[search];
                        break;
                    }
                }
                if (sweep == 0) {
                    sweep = &index->sweeps[sweepCount++];
                    sweep->recordCount = file->recordCount;
                    sweep->keepId = file->keepId;
                    sweep->vertices = mapBlockAt(block, file->verticesOffset);
                    sweep->yMax = file->yMax;
                    sweep->yMin = file->yMin;
                    sweep->xMax = file->xMax;
                    sweep->xMin = file->xMin;
                    sweep->zMax = file->zMax;
                    sweep->zMin = file->zMin;
                    sweep->records = (MapRecord *)file->records;
                }
                out->entries[entryIndex] = sweep;
            } else if ((type & 0xFF00) == 0x0500) {
                const MapMovingFloorData *file = (const MapMovingFloorData *)data;
                MapMovingFloor *floor = 0;

                for (search = 0; search < floorCount; search++) {
                    if (index->floors[search].records == (MapRecord *)file->records) {
                        floor = &index->floors[search];
                        break;
                    }
                }
                if (floor == 0) {
                    floor = &index->floors[floorCount++];
                    floor->recordCount = file->recordCount;
                    floor->keepId = file->keepId;
                    floor->vertices = mapBlockAt(block, file->verticesOffset);
                    floor->planes = mapBlockAt(block, file->planesOffset);
                    floor->kindTable = mapBlockAt(block, file->kindTableOffset);
                    floor->maxBounds = file->maxBounds;
                    floor->minBounds = file->minBounds;
                    floor->basePosition = file->basePosition;
                    floor->movedPosition = file->movedPosition;
                    floor->records = (MapRecord *)file->records;
                }
                out->entries[entryIndex] = floor;
            } else if ((type & 0xFF00) == 0x0400 || group->relocated == 0) {
                const MapFixupEntryData *file = (const MapFixupEntryData *)data;
                MapFixupEntry *mesh = 0;

                for (search = 0; search < meshCount; search++) {
                    if (index->meshes[search].records == (MapRecord *)file->records) {
                        mesh = &index->meshes[search];
                        break;
                    }
                }
                if (mesh == 0) {
                    mesh = &index->meshes[meshCount++];
                    mesh->recordCount = file->recordCount;
                    mesh->keepId = file->keepId;
                    mesh->vertices = mapBlockAt(block, file->verticesOffset);
                    mesh->planes = mapBlockAt(block, file->planesOffset);
                    mesh->kindTable = mapBlockAt(block, file->kindTableOffset);
                    mesh->records = (MapRecord *)file->records;
                }
                out->entries[entryIndex] = mesh;
            } else {
                out->entries[entryIndex] = data;
            }
        }
    }
    index->block = block;
    return index;
}

/* The index of a block that the relocation has run for: the one kept, or a new one. */
static MapBlockIndex *mapBlockIndexFind(const MapFixupBlock *block) {
    int search;

    for (search = 0; search < MAP_BLOCK_INDEX_COUNT; search++) {
        if (mapBlockIndices[search].block == block) {
            return &mapBlockIndices[search];
        }
    }
    return mapBlockIndexBuild(block);
}

/* Forgets the tables of the first group of each kind. */
static void mapBlockTablesClear(void) {
    mapGridIndex = 0;
    mapGridBlock = 0;
    mapSweepBlocks = 0;
    mapSweepBlockCount = 0;
    mapCameraAreas = 0;
    mapCameraAreaCount = 0;
    mapMovingFloors = 0;
    mapMovingFloorCount = 0;
}

/*
 * Fixes up a map block once: builds the host objects of its entries (the file keeps its offsets) and records the first
 * group of each kind. The two cell sizes of every grid record in the file are replaced by their inverse, as the
 * original did. Sets MAP_BLOCK_FIXED_UP when done.
 */
void x3_mapFixupBlockRelocate(MapFixupBlock *block) {
    MapBlockIndex *index;
    MapBlockGroup *group;
    int groupIndex;

    mapCurrentBlock = block;
    if (block == 0) {
        return;
    }
    if (block->flags & MAP_BLOCK_FIXED_UP) {
        return;
    }
    switch (block->flags) {
    default:
        mapCurrentBlock = 0;
        mapBlockTablesClear();
        return;
    case MAP_BLOCK_VALID:
        mapBlockTablesClear();
        index = mapBlockIndexBuild(block);
        if (index == 0) {
            mapCurrentBlock = 0;
            return;
        }
        for (groupIndex = 0; groupIndex < block->groupCount; groupIndex++) {
            group = &index->groups[groupIndex];
            if (group->type == MAP_GROUP_GRID_INDEX) {
                MapGridIndexHeader *grid = index->grid;
                MapGridRecord *records = (MapGridRecord *)((unsigned char *)grid + grid->recordsOffset);
                unsigned int recordCount = (grid->dataOffset - grid->recordsOffset) / sizeof(MapGridRecord);
                unsigned int recordIndex;

                for (recordIndex = 0; recordIndex < recordCount; recordIndex++) {
                    if (records[recordIndex].scaleX != 0.0f) {
                        records[recordIndex].scaleX = zgs_console_div(1.0f, records[recordIndex].scaleX);
                    }
                    if (records[recordIndex].scaleZ != 0.0f) {
                        records[recordIndex].scaleZ = zgs_console_div(1.0f, records[recordIndex].scaleZ);
                    }
                }
                mapGridIndex = grid;
                mapGridBlock = (const unsigned char *)block;
            } else if ((group->type & 0xFF00) == MAP_GROUP_KEEP_OFF) {
                if (mapSweepBlocks == 0) {
                    mapSweepBlocks = (MapSweepBlock **)group->entries;
                    mapSweepBlockCount = group->entryCount;
                }
            } else if ((group->type & 0xFF00) == 0x0500) {
                if (mapMovingFloors == 0) {
                    mapMovingFloors = (MapMovingFloor **)group->entries;
                    mapMovingFloorCount = group->entryCount;
                }
            } else if ((group->type & 0xFF00) == 0x0400) {
                if (mapCameraAreas == 0) {
                    mapCameraAreas = (MapFixupEntry **)group->entries;
                    mapCameraAreaCount = group->entryCount;
                }
            }
        }
        break;
    }
    block->flags |= MAP_BLOCK_FIXED_UP;
}

/*
 * Initialises the map collision state: fixes up the block, resets the flags and vectors and the probe defaults,
 * then binds the sound area object. The stage setup passes the collision block of the new map, the reset passes 0.
 */
void x3_mapCollisionInit(MapFixupBlock *block) {
    x3_mapFixupBlockRelocate(block);
    x3_keepOffSetAll();
    x3_slopeResetAll();
    x3_elevatorTableReset();
    x3_cameraAreaMaskSetAll();
    x3_mapFloorLightInit();
    x3_mapSoundAreaInit();
}

/*
 * Finds an entry of the current block with the given group type and keep id. keepId -1 takes the first entry. For a
 * group that holds only offsets (relocation byte 3, the camera path table) it returns the address that the word at
 * +0x04 of the first entry names, for a keep id of -1, and the entry itself otherwise. An entry of a group with
 * relocation byte 1 (the marker table) is its address in the file. The original read the first entry of a group that
 * had none, such a group gives 0 here.
 */
MapRecordGroup *x3_mapRecordGroupFind(int groupType, int keepId) {
    MapFixupBlock *block = mapCurrentBlock;
    MapBlockIndex *index;
    MapBlockGroup *group;
    void *entry;
    int groupIndex;
    int entryIndex;

    if (block == 0) {
        return 0;
    }
    if (!(block->flags & MAP_BLOCK_FIXED_UP)) {
        x3_mapFixupBlockRelocate(block);
    }
    if (block->flags != MAP_BLOCK_LOADED) {
        return 0;
    }
    index = mapBlockIndexFind(block);
    if (index == 0) {
        return 0;
    }
    for (groupIndex = 0; groupIndex < block->groupCount; groupIndex++) {
        group = &index->groups[groupIndex];
        if (group->type != groupType) {
            continue;
        }
        if (keepId < 0 && group->relocated != 3) {
            return group->entryCount != 0 ? group->entries[0] : 0;
        }
        for (entryIndex = 0; entryIndex < group->entryCount; entryIndex++) {
            entry = group->entries[entryIndex];
            if (group->relocated == 3) {
                if (keepId == -1) {
                    return mapBlockAt(block, *(const unsigned int *)((const unsigned char *)entry + 4));
                }
                return entry;
            }
            if (mapEntryKeepId(entry) == keepId) {
                return entry;
            }
        }
    }
    return 0;
}

/*
 * Writes the default state of a collision object: no hit, unit weight 1.0, radius 0.5, and the default record set (the
 * start of the scratchpad in the original).
 */
void x3_mapCollisionObjectInit(MapCollisionObject *collisionObject) {
    unsigned char count = 4;

    collisionObject->stepLimit = -56;
    collisionObject->wallClass = -1;
    collisionObject->distance = MAP_HEIGHT_NONE;
    collisionObject->recordSet = &mapDefaultRecordSet;
    collisionObject->radius = 0.5f;
    collisionObject->movingFloorKeepId = 0;
    collisionObject->record = 0;
    collisionObject->previousRecord = 0;
    collisionObject->bits = 0;
    collisionObject->hitEdge = 0;
    collisionObject->missCount = 0;
    collisionObject->heightTolerance = 1.0f;
    collisionObject->block = 0;
    collisionObject->kind = 0;
    collisionObject->unitWeight = 1.0f;
    collisionObject->passCount = count;
}

/*
 * Squared XZ distance from point to the segment segmentStart-segmentEnd.
 * closestOffset gets the offset from the closest point; its w is 0 inside the segment, 1 past its end, 2 before its
 * start.
 */
f32 x3_mapEdgeClosestPoint(Vector4 *segmentStart, Vector4 *segmentEnd, Vector4 *point, Vector4 *closestOffset) {
    f32 segmentX;
    f32 segmentZ;
    f32 perpendicularX;
    f32 segmentT;

    segmentX = segmentEnd->x - segmentStart->x;
    segmentZ = segmentEnd->z - segmentStart->z;
    perpendicularX = -segmentZ;
    segmentT = zgs_console_div(perpendicularX * ((segmentStart->z - point->z) - segmentX) -
                                   segmentX * ((segmentStart->x - point->x) - perpendicularX),
                               segmentX * segmentX - segmentZ * perpendicularX);
    if (0.0f <= segmentT && segmentT <= 1.0f) {
        f32 insideX;
        f32 insideZ;

        insideX = point->x - (segmentStart->x + segmentX * segmentT);
        closestOffset->x = insideX;
        insideZ = point->z - (segmentStart->z + segmentZ * segmentT);
        closestOffset->z = insideZ;
        closestOffset->w = 0.0f;
        return insideX * insideX + insideZ * insideZ;
    }
    if (segmentT > 0.0f) {
        f32 endX;
        f32 endZ;

        endX = point->x - segmentEnd->x;
        closestOffset->x = endX;
        endZ = point->z - segmentEnd->z;
        closestOffset->z = endZ;
        closestOffset->w = 1.0f;
        return endX * endX + endZ * endZ;
    }
    {
        f32 startX;
        f32 startZ;

        startX = point->x - segmentStart->x;
        closestOffset->x = startX;
        startZ = point->z - segmentStart->z;
        closestOffset->z = startZ;
        closestOffset->w = 2.0f;
        return startX * startX + startZ * startZ;
    }
}

/*
 * Ray rayStart->rayEnd against the segment segStart->segEnd in XZ. On a crossing returns 1 and writes hit:
 * x and z pulled back from the segment, y the fraction along the segment, w the fraction along the ray.
 */
int x3_mapRaySegmentXZ(Vector4 *segStart, Vector4 *segEnd, Vector4 *rayStart, Vector4 *rayEnd, Vector4 *hit) {
    Vector4 segDelta;
    Vector4 rayDelta;
    f32 denominator;
    f32 numerator;
    f32 rayT;
    double absDeltaX;
    double absDeltaZ;

    segDelta.x = segEnd->x - segStart->x;
    segDelta.z = segEnd->z - segStart->z;
    rayDelta.x = rayEnd->x - rayStart->x;
    rayDelta.z = rayEnd->z - rayStart->z;
    denominator = rayDelta.x * segDelta.z - rayDelta.z * segDelta.x;
    if (denominator == 0.0f) {
        return 0;
    }
    numerator = segDelta.x * (rayStart->z - segStart->z) - segDelta.z * (rayStart->x - segStart->x);
    rayT = zgs_console_div(numerator, denominator);
    hit->w = rayT;
    if (!(0.0f <= rayT)) {
        return 0;
    }
    if (!(rayT <= 1.0f)) {
        return 0;
    }
    absDeltaX = segDelta.x;
    if (absDeltaX < 0.0) {
        absDeltaX = ZGS_DOUBLE(0.0 - absDeltaX);
    }
    absDeltaZ = segDelta.z;
    if (absDeltaZ < 0.0) {
        absDeltaZ = ZGS_DOUBLE(0.0 - absDeltaZ);
    }
    if (absDeltaX > absDeltaZ) {
        hit->y = zgs_console_div((rayStart->x + rayDelta.x * rayT) - segStart->x, segDelta.x);
    } else {
        hit->y = zgs_console_div((rayStart->z + rayDelta.z * rayT) - segStart->z, segDelta.z);
    }
    if (0.0f <= hit->y && hit->y <= 1.0f) {
        hit->x = segEnd->x - segDelta.x * (1.0f - hit->y) * 0.8f;
        hit->z = segEnd->z - segDelta.z * (1.0f - hit->y) * 0.8f;
        return 1;
    }
    return 0;
}

/*
 * Pushes the probe origin out of the open edges (neighbour -1) of a keep-off block, five passes, and on a push
 * sets the collision height and runs UnduCheckSubCrossCheck.
 */
void x3_mapPushOriginOutOfOpenEdges(MapRecordSet *set, MapSweepBlock *block, MapRecord *result) {
    int passIndex;
    int recordIndex;
    int edgeIndex;
    MapRecord *record;
    MapRecord *records;
    Vector4 *edgeA;
    Vector4 *edgeB;
    Vector4 *vertices;
    f32 radiusSq;
    f32 distance;
    f32 zeroValue;
    int hitFlag;

    hitFlag = 0;
    records = block->records;
    radiusSq = set->radius * set->radius;
    vertices = block->vertices;
    for (passIndex = 4; passIndex >= 0; passIndex--) {
        zeroValue = 0.0f;
        set->passZ = zeroValue;
        set->passX = zeroValue;
        record = records;
        for (recordIndex = 0; recordIndex < block->recordCount; recordIndex++, record++) {
            for (edgeIndex = 0; edgeIndex < 3; edgeIndex++) {
                if (record->neighbour[edgeIndex] != -1) {
                    continue;
                }
                if (edgeIndex == 0) {
                    edgeA = vertices + record->vertexIndex[0];
                    edgeB = vertices + record->vertexIndex[1];
                } else if (edgeIndex == 1) {
                    edgeA = vertices + record->vertexIndex[1];
                    edgeB = vertices + record->vertexIndex[2];
                } else {
                    edgeA = vertices + record->vertexIndex[0];
                    edgeB = vertices + record->vertexIndex[2];
                }
                distance = x3_mapEdgeClosestPoint(edgeA, edgeB, set->origin, &set->hit);
                if (!(distance <= radiusSq)) {
                    continue;
                }
                distance = zgs_console_sqrt(distance);
                if (distance != zeroValue) {
                    set->hit.x = set->hit.x * zgs_console_div(1.0f, distance);
                    set->hit.z = set->hit.z * zgs_console_div(1.0f, distance);
                } else {
                    set->hit.x = 0.5f;
                    set->hit.z = 0.5f;
                }
                distance = set->radius - distance;
                set->origin->x = set->origin->x + set->hit.x * distance;
                set->origin->z = set->origin->z + set->hit.z * distance;
                hitFlag = 1;
            }
        }
    }
    if (hitFlag != 0) {
        set->collisionHeight = MAP_HEIGHT_NONE;
        x3_UnduCheckSubCrossCheck(set, set->collisionObject, result);
    }
}

/*
 * Sweeps the open edges of a keep-off block against the probe segment, each crossing moves the origin to the hit and
 * runs UnduCheckSubCrossCheck.
 */
void x3_mapSweepOpenEdges(MapRecordSet *set, MapSweepBlock *block, MapRecord *result) {
    int recordIndex;
    int edge;
    MapRecord *record;
    Vector4 *edgeA;
    Vector4 *edgeB;
    Vector4 *vertices;

    vertices = block->vertices;
    record = block->records;
    for (recordIndex = 0; recordIndex < block->recordCount; recordIndex++, record++) {
        for (edge = 0; edge < 3; edge++) {
            if (record->neighbour[edge] != -1) {
                continue;
            }
            if (edge == 0) {
                edgeA = vertices + record->vertexIndex[0];
                edgeB = vertices + record->vertexIndex[1];
            } else if (edge == 1) {
                edgeA = vertices + record->vertexIndex[1];
                edgeB = vertices + record->vertexIndex[2];
            } else {
                edgeA = vertices + record->vertexIndex[0];
                edgeB = vertices + record->vertexIndex[2];
            }
            if (x3_mapRaySegmentXZ(set->origin, set->probeStart, edgeA, edgeB, &set->hit)) {
                set->origin->x = set->hit.x;
                set->origin->z = set->hit.z;
                set->collisionHeight = MAP_HEIGHT_NONE;
                x3_UnduCheckSubCrossCheck(set, set->collisionObject, result);
            }
        }
    }
}

/*
 * Sweeps the probe's block list. Blocks whose flag (keep id - 1) is off are skipped. For the others, up to three
 * attempts move the sample fraction by 0.35 until the probe is inside the block box, the 0.35 step is added in double
 * precision. Then mapSweepOpenEdges runs, and mapPushOriginOutOfOpenEdges too when the block's flag bit is active.
 */
void x3_mapSweepBlockList(MapRecordSet *set, MapRecord *result) {
    unsigned int blockCount;
    MapSweepBlock **blockTable;
    unsigned int blockIndex;
    int attemptIndex;
    MapSweepBlock *block;
    Vector4 *origin;
    Vector4 *probeStart;
    f32 sampleFraction;

    blockTable = mapSweepBlocks;
    blockCount = mapSweepBlockCount;
    if (set->collisionRecord == 0) {
        return;
    }
    for (blockIndex = 0; blockIndex < blockCount; blockIndex++) {
        sampleFraction = 0.0f;
        if (!x3_undulateFlagQuery(blockTable[blockIndex]->keepId - 1)) {
            continue;
        }
        origin = set->origin;
        probeStart = set->probeStart;
        for (attemptIndex = 2; attemptIndex >= 0; attemptIndex--) {
            block = blockTable[blockIndex];
            set->passX = origin->x + (probeStart->x - origin->x) * sampleFraction;
            set->passZ = origin->z + (probeStart->z - origin->z) * sampleFraction;
            if (origin->y < block->yMin - 0.01f || block->yMax + 0.01f < origin->y ||
                set->passZ < block->zMin - set->radius || block->zMax + set->radius < set->passZ ||
                set->passX < block->xMin - set->radius || block->xMax + set->radius < set->passX) {
                sampleFraction = ZGS_DOUBLE_TO_FLOAT((double)sampleFraction + 0.35);
                continue;
            }
            if (!x3_undulateFlagActive(blockIndex)) {
                x3_mapSweepOpenEdges(set, block, result);
            } else {
                x3_mapSweepOpenEdges(set, block, result);
                x3_mapPushOriginOutOfOpenEdges(set, block, result);
            }
            break;
        }
    }
}

/* .rodata named by the table in the other units (the strings are not read here). */
const char x3_gNameSeidText[8] = "seid";

const char x3_gNameCamxidText[8] = "camxid";

const char x3_gNameKeepoffText[8] = "keepoff";

const char x3_gNameSlopeoffText[16] = "slopeoff";

const char x3_gNameSlopeSpeedText[16] = "slopeSpeed";

const char x3_gNameSlopeSetText[16] = "slopeSet";

const char x3_gNameElvSetBoxText[16] = "elvSetBox";

const char x3_gNameElvMoveText[8] = "elvMove";

const char x3_gNameElvNoOutText[16] = "elvNoOut";

const char x3_gNameElvActiveText[16] = "elvActive";

/* Camera areas (group 0x04xx): sets the object kind (the camera code) from the kind table of the first triangle, in a
 * camera area mesh whose bit is switched on, that contains the probe origin. The planes pointer of such a mesh holds
 * the upper and the lower corner of the area. */
void x3_mapSetKindFromCameraAreas(MapRecordSet *set) {
    unsigned int groupCount = mapCameraAreaCount;
    MapFixupEntry **groupTable = mapCameraAreas;
    unsigned int groupIndex;

    for (groupIndex = 0; groupIndex < groupCount; groupIndex++) {
        MapRecordGroup *group;
        MapRecord *record;
        Vector4 *vertices;
        Vector4 *upperCorner;
        Vector4 *lowerCorner;
        int recordIndex;
        int found;

        if (x3_undulateMaskTestBit(groupTable[groupIndex]->keepId - 1) == 0) {
            continue;
        }
        group = groupTable[groupIndex];
        vertices = group->vertices;
        upperCorner = group->planes;
        lowerCorner = upperCorner + 1;
        if (set->origin->y < lowerCorner->y - 0.01f || upperCorner->y + 0.01f < set->origin->y ||
            set->origin->z < lowerCorner->z || upperCorner->z < set->origin->z || set->origin->x < lowerCorner->x ||
            upperCorner->x < set->origin->x) {
            continue;
        }
        found = 0;
        record = group->records;
        for (recordIndex = 0; recordIndex < group->recordCount; recordIndex++, record++) {
            if (x3_mapPointOutsideTriangle(set->origin, vertices + record->vertexIndex[0],
                                           vertices + record->vertexIndex[1], vertices + record->vertexIndex[2]) == 0) {
                found = 1;
                break;
            }
        }
        if (found) {
            set->collisionObject->kind = group->kindTable[record->kind].kindCode;
        }
    }
}

/* Plane distance of the probe origin to a record, or MAP_HEIGHT_NONE when the origin is outside the triangle. */
f32 x3_mapRecordPlaneDistance(const MapRecordSet *triangleSet, const MapRecord *candidateTriangle) {
    const Vector4 *origin = triangleSet->origin;
    const Vector4 *vertices = triangleSet->vertices;
    const Vector4 *firstCorner = vertices + candidateTriangle->vertexIndex[0];
    const Vector4 *secondCorner = vertices + candidateTriangle->vertexIndex[1];
    const Vector4 *thirdCorner = vertices + candidateTriangle->vertexIndex[2];

    if (x3_mapPointOutsideTriangle(origin, firstCorner, secondCorner, thirdCorner) == 0) {
        return x3_mapPlaneDistance(origin, firstCorner, triangleSet->planes + candidateTriangle->planeIndex);
    }
    return MAP_HEIGHT_NONE;
}

/* XZ distance from point to the segment start-end, the projection clamped to the segment. */
f32 x3_mapSegmentDistanceXZ(const Vector4 *start, const Vector4 *end, const Vector4 *point) {
    f32 segmentX = end->x - start->x;
    f32 segmentZ = end->z - start->z;
    f32 offsetX = point->x - start->x;
    f32 offsetZ = point->z - start->z;
    f32 projection =
        zgs_console_div(segmentX * offsetX + segmentZ * offsetZ, segmentX * segmentX + segmentZ * segmentZ);

    if (projection < 0.0f) {
        projection = 0.0f;
    }
    if (projection > 1.0f) {
        projection = 1.0f;
    }
    offsetX = point->x - (segmentX * projection + start->x);
    offsetZ = point->z - (segmentZ * projection + start->z);
    return __builtin_sqrtf(offsetX * offsetX + offsetZ * offsetZ);
}

/* Plane distance of the origin to a record when the origin is within 0.02 of one of its edges, else MAP_HEIGHT_NONE. */
f32 x3_UnduCheckSub(MapRecordSet *triangleSet, MapRecord *candidateTriangle) {
    Vector4 *origin = triangleSet->origin;
    Vector4 *first = triangleSet->vertices + candidateTriangle->vertexIndex[0];
    Vector4 *second = triangleSet->vertices + candidateTriangle->vertexIndex[1];
    Vector4 *third = triangleSet->vertices + candidateTriangle->vertexIndex[2];

    if (x3_mapSegmentDistanceXZ(first, second, origin) <= 0.02f) {
        return x3_mapPlaneDistance(origin, first, triangleSet->planes + candidateTriangle->planeIndex);
    }
    if (x3_mapSegmentDistanceXZ(second, third, origin) <= 0.02f) {
        return x3_mapPlaneDistance(origin, first, triangleSet->planes + candidateTriangle->planeIndex);
    }
    if (x3_mapSegmentDistanceXZ(first, third, origin) <= 0.02f) {
        return x3_mapPlaneDistance(origin, first, triangleSet->planes + candidateTriangle->planeIndex);
    }
    return MAP_HEIGHT_NONE;
}

/* Keeps candidateTriangle as the collision record when its height is nearer the origin height than the best hit so far.
 * Returns MAP_HIT_NONE, MAP_HIT_NEARER or MAP_HIT_FIRST. */
int x3_mapCheckSubHeightCheck(MapRecordSet *triangleSet, MapRecord *candidateTriangle, float height) {
    int hitStatus;
    float hitGap;
    float collisionGap;

    hitStatus = MAP_HIT_NONE;
    if (triangleSet->collisionHeight == MAP_HEIGHT_NONE) {
        hitStatus = MAP_HIT_FIRST;
    } else {
        hitGap = triangleSet->origin->y - height;
        if (hitGap < 0.0f) {
            hitGap = -hitGap;
        }
        collisionGap = triangleSet->origin->y - triangleSet->collisionHeight;
        if (collisionGap < 0.0f) {
            collisionGap = -collisionGap;
        }
        if (hitGap < collisionGap) {
            hitStatus = MAP_HIT_NEARER;
        }
    }
    switch (hitStatus) {
    case MAP_HIT_NEARER:
        if (triangleSet->origin->y + triangleSet->heightTolerance < height) {
            break;
        }
    case MAP_HIT_FIRST:
        triangleSet->collisionHeight = height;
        triangleSet->collisionRecord = candidateTriangle;
        break;
    default: break;
    }
    return hitStatus;
}

/* Walks the record set and passes each hit record to mapCheckSubHeightCheck unless its kind is 4. */
void x3_mapCheckAll(MapRecordSet *owner) {
    MapRecord *candidateTriangle;
    int triangleIndex;
    int triangleKind;
    f32 planeDistance;
    MapRecordSet *triangleSet = owner;

    candidateTriangle = triangleSet->records;
    if (mapGridIndex != 0 && x3_mapCheckGridCells(triangleSet, 0) != 0) {
        return;
    }
    for (triangleIndex = 0; triangleIndex < triangleSet->triangleCount; triangleIndex++) {
        planeDistance = x3_mapRecordPlaneDistance(triangleSet, candidateTriangle);
        if (planeDistance != MAP_HEIGHT_NONE) {
            triangleKind = candidateTriangle->kind;
            if (triangleSet->kindTable != 0) {
                triangleKind = triangleSet->kindTable[triangleKind].kindCode;
            }
            if (triangleKind != 4) {
                x3_mapCheckSubHeightCheck(triangleSet, candidateTriangle, planeDistance);
            }
        }
        candidateTriangle++;
    }
}

/* Like mapCheckAll, but takes each record's distance from UnduCheckSub (edge proximity). Runs unless mapCheckGridCells
 * handled the set. */
void x3_mapCheckAllByProbeDistance(MapRecordSet *triangleSet) {
    MapRecord *candidateTriangle;
    MapRecordKind *recordKinds;
    f32 distance;
    s32 triangleIndex;
    s32 triangleKind;

    candidateTriangle = triangleSet->records;
    if (mapGridIndex == 0 || x3_mapCheckGridCells(triangleSet, 1) == 0) {
        for (triangleIndex = 0; triangleIndex < triangleSet->triangleCount; triangleIndex++) {
            distance = x3_UnduCheckSub(triangleSet, candidateTriangle);
            if (distance != MAP_HEIGHT_NONE) {
                recordKinds = triangleSet->kindTable;
                triangleKind = candidateTriangle->kind;
                if (recordKinds != 0) {
                    triangleKind = recordKinds[triangleKind].kindCode;
                }
                if (triangleKind != 4) {
                    x3_mapCheckSubHeightCheck(triangleSet, candidateTriangle, distance);
                }
            }
            candidateTriangle += 1;
        }
    }
}

/*
 * Returns 1 when the record blocks the probe, 0 otherwise: a kind-3 record whose attribute matches the object, or the
 * 0x200 map-flag cases with a height step of 0.5 or more.
 */
int x3_mapRecordBlocksProbe(MapRecordSet *set, MapRecord *record) {
    MapCollisionObject *object;
    int hitKind;
    int objectKind;
    double offset;

    if (set->kindTable != 0) {
        hitKind = set->kindTable[record->kind].kindCode;
    } else {
        hitKind = record->kind;
    }
    set->hitKind = hitKind;
    object = set->collisionObject;
    if ((object->bits & 0x800) == 0 && ((unsigned int)hitKind & 0xffffff0fu) == 3) {
        int attribute = (unsigned short)set->hitKind & 0xf0;

        if (attribute == 0 || attribute == (object->wallClass << 4)) {
            return 1;
        }
    }
    objectKind = object->kind;
    if (((unsigned int)objectKind & 0xffffff00u) == 0x200) {
        if (((unsigned int)set->hitKind & 0xffffff00u) != 0x200) {
            if (x3_elevatorTestExitOpen(objectKind & 0xf) == 0) {
                return 1;
            }
            offset = (set->edgeStart->y + set->edgeEnd->y) * 0.5f - set->origin->y;
            if (offset < 0.0) {
                offset = ZGS_DOUBLE(0.0 - offset);
            }
            if (offset >= 0.5) {
                return 1;
            }
        }
    } else if (((unsigned int)set->hitKind & 0xffffff00u) == 0x200) {
        int elevatorIndex = set->hitKind & 0xf;

        if (x3_elevatorTestActive(elevatorIndex) == 0) {
            return 1;
        }
        x3_elevatorModelPositionWords(elevatorIndex, &set->elevatorPosition);
        offset = set->elevatorPosition.y - set->origin->y;
        if (offset < 0.0) {
            offset = ZGS_DOUBLE(0.0 - offset);
        }
        if (offset >= 0.5) {
            return 1;
        }
    }
    return 0;
}

/*
 * Edge test of a flagged record against the probe segment: returns 1 when the segment is parallel or its crossing falls
 * outside the edge, 0 when it crosses inside (or the flag gate fails).
 */
int x3_mapRecordEdgeMissesSegment(MapRecordSet *set, MapRecord *record) {
    DoublewordAlignedVector4 side;
    unsigned int flags;
    unsigned int sideIndex;
    float cross;
    float edgeParam;
    Vector4 *probe;

    flags = set->hitKind;
    if ((flags & 0xffff0000) == 0x10000 && set->collisionObject->kind != (int)flags && (flags & 0xf00) == 0 &&
        (flags & 0xf) >= 4) {
        sideIndex = (flags >> 4) & 0xf;
        side = (DoublewordAlignedVector4){set->step.x, 0.0f, set->step.z, 1.0f};
        side.w = x3_MMathCalcLength((Vector4 *)&side);
        x3_slopeApplyPush(&side, &side, sideIndex);
        {
            DoublewordAlignedVector4 recordEdge;

            {
                DoublewordAlignedVector4 edgeTemp;
                Vector4 *end = set->edgeEnd;
                Vector4 *start = set->edgeStart;

                edgeTemp.x = start->x - end->x;
                edgeTemp.y = 0.0f;
                edgeTemp.z = start->z - end->z;
                edgeTemp.w = 1.0f;
                recordEdge = edgeTemp;
            }
            cross = side.x * recordEdge.z - side.z * recordEdge.x;
            if (cross == 0.0f) {
                return 1;
            }
            probe = set->probeStart;
            edgeParam = zgs_console_div(
                recordEdge.x * (probe->z - set->edgeEnd->z) - recordEdge.z * (probe->x - set->edgeEnd->x), cross);
            if (0.0f <= edgeParam && edgeParam <= 1.0f) {
                return 0;
            }
            return 1;
        }
    }
    return 0;
}

/*
 * Finds the edge of the record that the probe move crosses: returns 4 when the probe stays inside, i + 1 for an open
 * edge i, i + 257 when the neighbour blocks, otherwise the address of the neighbour record to continue from (0 when
 * none). A result of 512 or more is a record. The triangle goes in as vertex arguments of the edge tests, the original
 * kept it in vector registers.
 */
intptr_t x3_mapStepRecord(MapRecordSet *set, MapRecord *record, Vector4 *probeStart, Vector4 *probeEnd) {
    s32 i;
    s32 j;
    s32 neighbourIndex;
    s32 kindValue;
    MapRecord *neighbourRecord;
    Vector4 *edgeStart;
    Vector4 *edgeEnd;
    f32 crossStart;
    f32 crossEnd;

    set->triangleVertex[0] = set->vertices + record->vertexIndex[0];
    set->triangleVertex[1] = set->vertices + record->vertexIndex[1];
    set->triangleVertex[2] = set->vertices + record->vertexIndex[2];
    x3_mapStoreEdgePlanes(set->planeA, set->triangleVertex[0], set->triangleVertex[1], set->triangleVertex[2],
                          probeEnd);
    if (set->planeA[0] <= 0.0f && set->planeA[1] <= 0.0f && set->planeA[2] <= 0.0f) {
        return 4;
    }
    x3_mapStoreEdgePlanes(set->planeB, set->triangleVertex[0], set->triangleVertex[1], set->triangleVertex[2],
                          probeStart);
    for (i = 0; i < 3; i++) {
        if (!(set->planeB[i] <= 0.0f && 0.0f <= set->planeA[i] &&
              !(set->planeB[i] == 0.0f && set->planeA[i] == 0.0f))) {
            continue;
        }
        edgeStart = set->triangleVertex[i];
        set->edgeStart = edgeStart;
        j = i + 1;
        if (j >= 3) {
            j = 0;
        }
        edgeEnd = set->triangleVertex[j];
        set->edgeEnd = edgeEnd;
        /* The sides of the two ends of the edge against the segment from probeStart to probeEnd. */
        crossStart = mapEdgeSide(edgeStart, probeStart, probeEnd);
        crossEnd = mapEdgeSide(edgeEnd, probeStart, probeEnd);
        if ((crossStart <= 0.0f && 0.0f <= crossEnd) || (0.0f <= crossStart && crossEnd <= 0.0f)) {
            neighbourIndex = record->neighbour[i];
            if (neighbourIndex == -1) {
                kindValue = record->kind;
                if (set->kindTable != 0) {
                    kindValue = set->kindTable[record->kind].kindCode;
                }
                set->hitKind = kindValue;
                return i + 1;
            }
            neighbourRecord = set->records + neighbourIndex;
            if (x3_mapRecordBlocksProbe(set, neighbourRecord) != 0) {
                return i + 257;
            }
            if (x3_mapRecordEdgeMissesSegment(set, neighbourRecord) != 0) {
                return i + 257;
            }
            return (intptr_t)neighbourRecord;
        }
    }
    return 0;
}

/*
 * Slides the probe along the walls of the record set: up to passCount passes of mapStepRecord, recording the collision
 * record and height and moving the origin to the wall contact.
 */
void x3_UnduCheckSubCrossCheck(MapRecordSet *set, MapCollisionObject *object, MapRecord *record) {
    Vector4 *probeStart;
    Vector4 *origin;
    MapRecord *currentRecord;
    MapRecord *hitRecord;
    Vector4 *edgeStart;
    Vector4 *edgeEnd;
    Vector4 *wallStart;
    Vector4 *wallEnd;
    intptr_t stepResult;
    int exitCode;
    int nextIndex;
    int wallNext;
    f32 bestAlign;
    f32 alignment;
    f32 edgeLength;
    f32 edgeX;
    f32 edgeZ;
    f32 moveX;
    f32 moveZ;
    int flipped;
    f32 pathX;
    f32 pathZ;
    f32 motionX;
    f32 motionZ;
    f32 hitT;
    f32 wallT;
    f32 inverseLength;
    f32 wallZ;
    f32 wallX;
    f32 pathInverse;
    f32 planeDistance;

    probeStart = set->probeStart;
    origin = set->origin;
    set->step.x = origin->x - probeStart->x;
    set->step.z = origin->z - probeStart->z;
    bestAlign = 0.0f;
    currentRecord = record;
    set->blockCount = object->passCount;
    if (set->blockCount != 0) {
        do {
            set->triangleVertex[2] = 0;
            set->triangleVertex[1] = 0;
            set->triangleVertex[0] = 0;
            exitCode = 0;
            set->loopCount = object->stepLimit;
            if (set->loopCount != 0) {
                do {
                    stepResult = x3_mapStepRecord(set, currentRecord, set->probeStart, set->origin);
                    if (stepResult < 512) {
                        if (stepResult == 4) {
                            planeDistance = x3_mapPlaneDistance(set->origin, set->triangleVertex[0],
                                                                set->planes + currentRecord->planeIndex);
                            x3_mapCheckSubHeightCheck(set, currentRecord, planeDistance);
                        }
                        exitCode = (int)stepResult;
                        break;
                    }
                    currentRecord = (MapRecord *)stepResult;
                    set->loopCount--;
                } while (set->loopCount != 0);
            }
            exitCode = (exitCode < 512) ? exitCode : 0;
            if (set->hitKind == 4) {
                set->collisionRecord = 0;
                set->collisionHeight = MAP_HEIGHT_NONE;
                x3_mapCheckAll(set);
                if (set->collisionRecord != 0) {
                    break;
                }
            }
            if (exitCode == 0 || exitCode == 4) {
                break;
            }
            hitRecord = set->collisionRecord;
            if (hitRecord != 0) {
                if (exitCode == 1) {
                    set->hitEdge = hitRecord->vertexIndex[0] | (hitRecord->vertexIndex[1] << 16);
                } else if (exitCode == 2) {
                    set->hitEdge = hitRecord->vertexIndex[1] | (hitRecord->vertexIndex[2] << 16);
                } else if (exitCode == 3) {
                    set->hitEdge = hitRecord->vertexIndex[0] | (hitRecord->vertexIndex[2] << 16);
                }
            }
            /* An edge code plus 256 (a wall neighbour) becomes the edge code. */
            exitCode = (unsigned char)exitCode;
            switch (object->bits & 7) {
            case 0:
            case 1:
            default: exitCode = 4; break;
            case 2:
                nextIndex = (exitCode < 3) ? exitCode : 0;
                edgeStart = set->triangleVertex[exitCode - 1];
                edgeEnd = set->triangleVertex[nextIndex];
                flipped = 0;
                edgeX = edgeStart->x - edgeEnd->x;
                edgeZ = edgeStart->z - edgeEnd->z;
                moveX = origin->x - probeStart->x;
                moveZ = origin->z - probeStart->z;
                motionX = set->step.x;
                motionZ = set->step.z;
                hitT = __builtin_sqrtf(motionX * motionX + motionZ * motionZ);
                edgeLength = __builtin_sqrtf(edgeX * edgeX + edgeZ * edgeZ);
                alignment = zgs_console_div(edgeX * motionX + edgeZ * motionZ, edgeLength * hitT);
                if (set->blockCount == object->passCount) {
                    bestAlign = alignment;
                } else if (set->blockCount != 1) {
                    if (bestAlign < 0.0f) {
                        if (alignment > 0.0f) {
                            flipped = 1;
                        }
                    } else if (bestAlign > 0.0f && alignment < 0.0f) {
                        flipped = 2;
                    }
                }
                if (alignment != 0.0f && set->blockCount >= 3 && flipped == 0) {
                    currentRecord = record;
                    moveX = -edgeZ;
                    moveZ = edgeX;
                    alignment = (moveX * edgeZ) - (moveZ * moveZ);
                    hitT = zgs_console_div((edgeX * (origin->z - set->triangleVertex[nextIndex]->z)) -
                                               (edgeZ * (origin->x - set->triangleVertex[nextIndex]->x)),
                                           alignment);
                    hitT += 0.001f;
                    origin->x = origin->x + moveX * hitT;
                    origin->z = origin->z + moveZ * hitT;
                    exitCode = 0;
                } else {
                    alignment = (moveX * edgeZ) - (moveZ * edgeX);
                    hitT = zgs_console_div((edgeX * (probeStart->z - set->triangleVertex[nextIndex]->z)) -
                                               (edgeZ * (probeStart->x - set->triangleVertex[nextIndex]->x)),
                                           alignment);
                    if (hitT > 0.0f && hitT <= 1.0f && set->blockCount != 1) {
                        inverseLength = zgs_console_div(1.0f, __builtin_sqrtf(moveX * moveX + moveZ * moveZ));
                        currentRecord = record;
                        origin->x = (probeStart->x + moveX * hitT) - moveX * inverseLength * 0.01f;
                        origin->z = (probeStart->z + moveZ * hitT) - moveZ * inverseLength * 0.01f;
                    } else {
                        currentRecord = record;
                        origin->x = probeStart->x;
                        origin->z = probeStart->z;
                    }
                    if (set->blockCount == 1) {
                        exitCode = 4;
                        planeDistance =
                            x3_mapPlaneDistance(set->origin, set->triangleVertex[0], set->planes + record->planeIndex);
                        set->collisionRecord = record;
                        goto storeHeight;
                    } else {
                        exitCode = 0;
                    }
                }
                break;
            case 3:
                wallNext = (exitCode < 3) ? exitCode : 0;
                wallStart = set->triangleVertex[exitCode - 1];
                wallEnd = set->triangleVertex[wallNext];
                pathX = origin->x - probeStart->x;
                pathZ = origin->z - probeStart->z;
                wallX = wallStart->x - wallEnd->x;
                wallZ = wallStart->z - wallEnd->z;
                wallT = zgs_console_div((wallX * (probeStart->z - wallEnd->z)) - (wallZ * (probeStart->x - wallEnd->x)),
                                        (pathX * wallZ) - (pathZ * wallX));
                pathInverse = zgs_console_div(1.0f, __builtin_sqrtf(pathX * pathX + pathZ * pathZ));
                origin->x = (probeStart->x + pathX * wallT) - pathX * pathInverse * 0.01f;
                origin->z = (probeStart->z + pathZ * wallT) - pathZ * pathInverse * 0.01f;
                exitCode = 4;
                planeDistance =
                    x3_mapPlaneDistance(set->origin, set->triangleVertex[0], set->planes + currentRecord->planeIndex);
                set->collisionRecord = currentRecord;
            storeHeight:
                set->collisionHeight = planeDistance;
                set->origin->y = planeDistance;
                break;
            }
        } while (exitCode != 4 && --set->blockCount != 0);
    }
    if (set->blockCount == 0) {
        set->collisionRecord = record;
        set->collisionHeight = object->distance;
        set->origin->x = set->probeStart->x;
        set->origin->y = set->probeStart->y;
        set->origin->z = set->probeStart->z;
    }
}

/* The work arrays of mapPushOriginOutOfRecordEdges. The original carved them out of the scratchpad after the record
 * set: the frontier records and their edge numbers (300 each, the walk stops when the frontier passes 300), the visited
 * bits of the triangles of the set and the vertex numbers of the contact edges. One slot more than the limit is
 * kept for the record that is written before the limit test. */
#define MAP_FRONTIER_LIMIT 300
#define MAP_CONTACT_LIMIT 2048
static short mapFrontier[MAP_FRONTIER_LIMIT + 4];
static signed char mapFrontierEdges[MAP_FRONTIER_LIMIT + 4];
static unsigned int mapVisitedBits[(0x10000 >> 5) + 1];
static short mapContactVertices[MAP_CONTACT_LIMIT];

/*
 * Pushes the probe origin out of the triangles that touch the collision record: a flood over neighbouring records
 * collects the edges close to the probe, up to ten push steps move the origin, then UnduCheckSubCrossCheck runs again.
 */
void x3_mapPushOriginOutOfRecordEdges(MapRecordSet *set, MapCollisionObject *object, MapRecord *record) {
    Vector4 closestOffset = {0.0f, 0.0f, 0.0f, 0.0f};
    Vector4 savedStart;
    f32 pushX;
    f32 pushZ;
    Vector4 stepVector = {0.0f, 0.0f, 0.0f, 0.0f};
    f32 distance;
    f32 stepScale;
    f32 oneValue = 1.0f;
    f32 radiusSquared;
    f32 snapSquared;
    short *frontier;
    signed char *frontierEdges;
    unsigned int *visitedBits;
    short *contactVertices;
    unsigned int visitedByteCount;
    int visitedWordCount;
    int triangleCount;
    MapRecord *frontierRecord;
    MapRecord *neighbourRecord;
    MapRecord *savedRecord;
    int iteration;
    int frontierCount;
    /* the BFS scan start, then the contact count of the step loop (one variable, two roles). */
    int frontierMark;
    int scanEnd;
    int contactVertexCount;
    int scanIndex;
    int edge;
    int edgeSlot;
    int firstVertex;
    int secondVertex;
    unsigned int visitedBit;
    short neighbourIndex;

    savedStart = *set->probeStart;
    triangleCount = set->triangleCount;
    *set->probeStart = *set->origin;
    radiusSquared = set->radius * set->radius;
    snapSquared = set->radius * 1.2f * set->radius * 1.2f;
    frontier = mapFrontier;
    visitedWordCount = (triangleCount >> 5) + 1;
    visitedByteCount = visitedWordCount * 4;
    frontierEdges = mapFrontierEdges;
    visitedBits = mapVisitedBits;
    contactVertices = mapContactVertices;
    for (iteration = 0; iteration < 10; iteration++) {
        frontier[0] = (short)(set->collisionRecord - set->records);
        frontierMark = 0;
        memset(visitedBits, 0, visitedByteCount);
        visitedBits[frontier[0] >> 5] |= 1 << (frontier[0] & 0x1F);
        frontierEdges[0] = 4;
        scanEnd = 1;
        frontierCount = 1;
        contactVertexCount = 0;
        for (;;) {
            for (scanIndex = frontierMark; scanIndex < scanEnd; scanIndex++) {
                frontierRecord = &set->records[frontier[scanIndex]];
                for (edge = 0; edge < 3; edge++) {
                    if (frontierEdges[scanIndex] == edge) {
                        continue;
                    }
                    if (edge == 0) {
                        firstVertex = frontierRecord->vertexIndex[0];
                        secondVertex = frontierRecord->vertexIndex[1];
                    } else {
                        if (edge == 1) {
                            firstVertex = frontierRecord->vertexIndex[1];
                        } else {
                            firstVertex = frontierRecord->vertexIndex[0];
                        }
                        secondVertex = frontierRecord->vertexIndex[2];
                    }
                    set->edgeStart = set->vertices + firstVertex;
                    set->edgeEnd = set->vertices + secondVertex;
                    if (x3_mapEdgeClosestPoint(set->edgeStart, set->edgeEnd, set->origin, &closestOffset) <=
                        snapSquared) {
                        if (frontierRecord->neighbour[edge] == -1) {
                            contactVertices[contactVertexCount++] = firstVertex;
                            contactVertices[contactVertexCount++] = secondVertex;
                            continue;
                        }
                        if (x3_mapRecordBlocksProbe(set, &set->records[frontierRecord->neighbour[edge]]) != 0) {
                            contactVertices[contactVertexCount++] = firstVertex;
                            contactVertices[contactVertexCount++] = secondVertex;
                            continue;
                        }
                        neighbourIndex = frontierRecord->neighbour[edge];
                        visitedBit = 1 << (frontierRecord->neighbour[edge] & 0x1F);
                        if ((visitedBits[neighbourIndex >> 5] & visitedBit) != 0) {
                            continue;
                        }
                        frontier[frontierCount] = frontierRecord->neighbour[edge];
                        visitedBits[neighbourIndex >> 5] |= visitedBit;
                        neighbourRecord = &set->records[neighbourIndex];
                        for (edgeSlot = 0; edgeSlot < 3; edgeSlot++) {
                            if (neighbourRecord->neighbour[edgeSlot] == frontier[scanIndex]) {
                                frontierEdges[frontierCount] = edgeSlot;
                                break;
                            }
                        }
                        frontierCount++;
                        if (frontierCount > MAP_FRONTIER_LIMIT) {
                            return;
                        }
                    }
                }
            }
            frontierMark = scanEnd;
            if (frontierCount == scanEnd) {
                break;
            }
            scanEnd = frontierCount;
        }
        if (contactVertexCount == 0) {
            return;
        }
        pushX = set->origin->x - savedStart.x;
        pushZ = set->origin->z - savedStart.z;
        stepScale = __builtin_sqrtf(pushX * pushX + pushZ * pushZ);
        stepVector.x = pushX;
        stepVector.z = pushZ;
        scanEnd = 1;
        if (contactVertexCount != 2) {
            scanEnd = (int)(zgs_console_to_uint(zgs_console_div(stepScale, set->radius * 0.04f)) + 1u);
            if (scanEnd > 10) {
                scanEnd = 10;
            }
        }
        pushX = scanEnd;
        pushZ = zgs_console_div(oneValue, pushX);
        stepVector.x *= pushZ;
        stepVector.z *= pushZ;
        *set->origin = savedStart;
        edge = 0;
        for (scanIndex = 0; scanIndex < scanEnd; scanIndex++) {
            set->origin->x += stepVector.x;
            set->origin->z += stepVector.z;
            frontierCount = 0;
            frontierMark = 0;
            pushX = 0.0f;
            pushZ = 0.0f;
            for (edgeSlot = 0; edgeSlot < contactVertexCount; edgeSlot += 2) {
                distance =
                    x3_mapEdgeClosestPoint(&set->vertices[contactVertices[edgeSlot]],
                                           &set->vertices[contactVertices[edgeSlot + 1]], set->origin, &closestOffset);
                if (distance <= radiusSquared) {
                    edge++;
                    set->hitEdge = contactVertices[edgeSlot] | (contactVertices[edgeSlot + 1] << 16);
                    if (closestOffset.w == 0.0f) {
                        distance = zgs_console_sqrt(distance);
                        if (distance != 0.0f) {
                            closestOffset.x *= zgs_console_div(1.0f, distance);
                            closestOffset.z *= zgs_console_div(1.0f, distance);
                        } else {
                            closestOffset.x = 0.5f;
                            closestOffset.z = 0.5f;
                        }
                        frontierCount++;
                        distance = (set->radius - distance) + 0.001f;
                        pushX += closestOffset.x * distance;
                        pushZ += closestOffset.z * distance;
                    } else if (closestOffset.w == 1.0f) {
                        frontier[frontierMark++] = edgeSlot + 1;
                    } else {
                        frontier[frontierMark++] = edgeSlot;
                    }
                }
            }
            if (frontierCount != 0) {
                stepScale = zgs_console_div(oneValue, (f32)frontierCount);
                set->origin->x += pushX * stepScale;
                set->origin->z += pushZ * stepScale;
            }
            for (edgeSlot = 0; edgeSlot < frontierMark; edgeSlot++) {
                int vertex = contactVertices[frontier[edgeSlot]];

                pushX = set->origin->x - set->vertices[vertex].x;
                pushZ = set->origin->z - set->vertices[vertex].z;
                distance = pushX * pushX + pushZ * pushZ;
                if (distance <= radiusSquared) {
                    distance = zgs_console_sqrt(distance);
                    if (distance != 0.0f) {
                        stepScale = zgs_console_div(oneValue, distance);
                        pushX *= stepScale;
                        pushZ *= stepScale;
                    } else {
                        pushX = 0.5f;
                        pushZ = 0.5f;
                    }
                    distance = (set->radius - distance) + 0.001f;
                    set->origin->x += pushX * distance;
                    set->origin->z += pushZ * distance;
                }
            }
        }
        if (edge == 0) {
            return;
        }
        pushX = set->collisionHeight;
        set->collisionHeight = MAP_HEIGHT_NONE;
        savedRecord = set->collisionRecord;
        x3_UnduCheckSubCrossCheck(set, object, record);
        if (set->collisionHeight == MAP_HEIGHT_NONE) {
            set->collisionRecord = savedRecord;
            set->collisionHeight = pushX;
        }
    }
}

/*
 * Writes the hit state of the object (record, kind, distance, unit weight, flags) from the record set and returns
 * the collision height.
 */
f32 x3_UnduCheckResultCheck(MapRecordSet *set, MapCollisionObject *object, Vector4 *position) {
    Vector4 delta;
    Vector4 *plane;
    unsigned int kind;
    unsigned short bits;
    f32 length;
    f32 product;
    double heightOffset;
    f32 scale;
    f32 deltaX;

    bits = object->bits & 0xefff;
    object->bits = bits;
    object->hitEdge = set->hitEdge;
    object->distance = set->collisionHeight;
    if (set->collisionRecord != 0) {
        object->previousRecord = object->record;
        object->record = set->collisionRecord;
        if (set->kindTable != 0) {
            kind = set->kindTable[set->collisionRecord->kind].kindCode;
        } else {
            kind = set->collisionRecord->kind;
        }
        object->kind = kind;
        if (set->planes == 0 || set->motion == 0) {
            object->unitWeight = 1.0f;
        } else if (object->bits & 0x10) {
            object->unitWeight = 1.0f;
            if ((kind & 0xffff0000) == 0x10000) {
                if ((kind & 0xf00) == 0 && (kind & 0xf) < 4) {
                    plane = set->planes + set->collisionRecord->planeIndex;
                    deltaX = position->x - set->origin->x;
                    delta.y = 0.0f;
                    delta.x = deltaX;
                    delta.z = position->z - set->origin->z;
                    delta.w = 1.0f;
                    length = x3_MMathCalcLength(&delta);
                    delta.x = 0.0f - plane->x * plane->y;
                    delta.y = 1.0f - plane->y;
                    delta.z = 0.0f - plane->z * plane->y;
                    product = length * x3_MMathCalcLength(&delta);
                    if (product == 0.0f) {
                        object->unitWeight = 1.0f;
                    } else {
                        heightOffset = (double)(set->heightBase - set->collisionHeight);
                        if (heightOffset < 0.0) {
                            heightOffset = ZGS_DOUBLE(0.0 - heightOffset);
                        }
                        scale = ZGS_DOUBLE_TO_FLOAT(heightOffset / (double)product);
                        object->unitWeight = scale;
                        if (1.0f < scale) {
                            object->unitWeight = 1.0f;
                        }
                    }
                }
            } else {
                delta.x = position->x - set->origin->x;
                delta.y = set->heightBase - set->collisionHeight;
                delta.z = position->z - set->origin->z;
                delta.w = 1.0f;
                {
                    f32 span = x3_MMathCalcLength(&delta);
                    if (0.001f <= span) {
                        delta.x = position->x - set->origin->x;
                        delta.y = 0.0f;
                        delta.z = position->z - set->origin->z;
                        object->unitWeight = x3_MMathCalcLength(&delta) / span;
                    }
                }
            }
        }
        if (((unsigned int)object->kind & ~0xffu) == 0x200) {
            x3_elevatorModelPositionWords(object->kind & 0xf, &set->elv);
            set->collisionHeight = set->elv.y;
            object->unitWeight = 1.0f;
        }
        object->movingFloorKeepId = set->activeKeepId;
        if (set->motion != 0) {
            position->x = set->origin->x;
            position->z = set->origin->z;
        }
    } else {
        object->record = 0;
        object->kind = 0;
        if ((bits & 7) == 1 && set->motion != 0) {
            position->x = set->origin->x;
            position->z = set->origin->z;
        }
    }
    return set->collisionHeight;
}

/*
 * Binds the record set of a collision object to its block group for a probe (the default set when it names none).
 * Returns 0 when there is no block to probe. A delta with a lane whose bits are 0x7FFFFFFF means no motion. The
 * original read the flags of the current block before testing it for 0 (mapBindAndSnapObject can call this without a
 * block), that read can only lead to a relocation of block 0, which changes nothing, so it is skipped.
 */
MapRecordSet *x3_mapSetupCollisionObject(Vector4 *position, const Vector4 *delta, MapCollisionObject *collisionObject) {
    MapRecordSet *setup;
    MapRecordGroup *group;
    MapFixupBlock *block;

    block = mapCurrentBlock;
    setup = collisionObject->recordSet;
    if (block != 0 && !(block->flags & MAP_BLOCK_FIXED_UP)) {
        x3_mapFixupBlockRelocate(block);
        block = mapCurrentBlock;
        if (block == 0) {
            return 0;
        }
    }
    group = collisionObject->block;
    if (setup == 0) {
        setup = &mapDefaultRecordSet;
    }
    if (group == 0) {
        if (block != 0) {
            if ((block->flags & 0x7F) == MAP_BLOCK_VALID) {
                group = x3_mapRecordGroupFind(256, -1);
                if (group == 0) {
                    return 0;
                }
            } else {
                return 0;
            }
        } else {
            return 0;
        }
    }
    setup->vertices = group->vertices;
    setup->triangleCount = group->recordCount;
    setup->heightTolerance = collisionObject->heightTolerance;
    setup->collisionHeight = MAP_HEIGHT_NONE;
    setup->planes = group->planes;
    setup->records = group->records;
    setup->kindTable = group->kindTable;
    setup->collisionObject = collisionObject;
    setup->collisionRecord = 0;
    collisionObject->hitEdge = 0;
    setup->start.x = position->x;
    setup->start.y = position->y;
    setup->start.z = position->z;
    setup->motion = delta;
    setup->hitEdge = 0;
    setup->radius = collisionObject->radius;
    setup->heightBase = position->y;
    setup->activeKeepId = collisionObject->movingFloorKeepId;
    setup->probeStart = &setup->start;
    setup->origin = &setup->end;
    if (delta != 0 && (zgs_vec_float_bits(delta->x) == 0x7FFFFFFF || zgs_vec_float_bits(delta->y) == 0x7FFFFFFF ||
                       zgs_vec_float_bits(delta->z) == 0x7FFFFFFF)) {
        setup->motion = 0;
    }
    return setup;
}

/* Snaps the position in XZ to the nearest triangle centroid of the record set, starting from the origin. */
void x3_mapSnapToNearestTriangle(Vector4 *position, MapCollisionObject *collisionObject) {
    MapRecordSet *set = collisionObject->recordSet;
    MapRecord *record = set->records;
    int recordIndex;

    set->origin->x = set->probeStart->x = position->x;
    set->origin->z = set->probeStart->z = position->z;
    set->origin->w = 1000000.0f;
    for (recordIndex = 0; recordIndex < set->triangleCount; recordIndex++) {
        Vector4 *vertex0 = set->vertices + record->vertexIndex[0];
        Vector4 *vertex1 = set->vertices + record->vertexIndex[1];
        Vector4 *vertex2 = set->vertices + record->vertexIndex[2];
        f32 offsetX = (vertex0->x + vertex1->x + vertex2->x) / 3.0f - set->probeStart->x;
        f32 offsetZ = (vertex0->z + vertex1->z + vertex2->z) / 3.0f - set->probeStart->z;
        f32 distanceSquared = offsetX * offsetX + offsetZ * offsetZ;

        if (distanceSquared < set->origin->w) {
            set->origin->w = distanceSquared;
            set->origin->x = offsetX;
            set->origin->z = offsetZ;
        }
        record++;
    }
    position->x = set->origin->x + set->probeStart->x;
    position->z = set->origin->z + set->probeStart->z;
}

/* Sets the moved position of the moving floor mesh (group 0x05xx) with keep id keepId to its base position minus delta.
 */
void x3_mapMovingFloorSetOrigin(s32 keepId, Vector4 *delta) {
    unsigned int groupCount = mapMovingFloorCount;
    MapMovingFloor **groupTable = mapMovingFloors;
    unsigned int groupIndex;

    for (groupIndex = 0; groupIndex < groupCount; groupIndex++) {
        MapMovingFloor *group = groupTable[groupIndex];

        if (group->keepId == keepId) {
            Vu0SefSubVectorXYZ(&group->movedPosition, &group->basePosition, delta);
            return;
        }
    }
}

/*
 * Moving floor probe: tests the moving floor meshes (group 0x05xx) against the probe position shifted by the moved
 * position of each mesh. On a hit it runs the triangle probe and returns 1.
 */
int x3_mapMovingFloorProbe(MapRecordSet *set) {
    MapMovingFloor **groupTable = mapMovingFloors;
    unsigned int groupCount = mapMovingFloorCount;
    unsigned int groupIndex;
    Vector4 shift = {0.0f, 0.0f, 0.0f, 0.0f};
    Vector4 probeShift = {0.0f, 0.0f, 0.0f, 0.0f};
    MapMovingFloor *group;
    MapRecord *record;
    MapRecord *firstRecord;
    Vector4 *vertices;
    int found;
    int triangleIndex;
    int elevatorIndex;
    int kind;
    f32 distance;

    kind = set->collisionObject->kind;
    if (((unsigned int)kind & ~0xFFu) == 0x200 && x3_elevatorTestMoving(elevatorIndex = kind & 0xF) != 0) {
        x3_elevatorStepWords(elevatorIndex, &probeShift);
        set->probeStart->x += probeShift.x;
        set->probeStart->z += probeShift.z;
    }
    for (groupIndex = 0; groupIndex < groupCount; groupIndex++) {
        group = groupTable[groupIndex];
        if (x3_elevatorTestActive(group->keepId - 1) != 0) {
            continue;
        }
        if (x3_elevatorTestExitOpen(group->keepId - 1) != 0) {
            continue;
        }
        vertices = group->vertices;
        x3_elevatorModelPositionWords(group->keepId - 1, &shift);
        Vu0SefAddVectorXYZ(&shift, &shift, &group->movedPosition);
        set->probeStart = &set->workStart;
        set->origin = &set->workOrigin;
        set->probeStart->x = set->start.x - shift.x;
        set->probeStart->y = set->start.y - shift.y;
        set->probeStart->z = set->start.z - shift.z;
        if (set->probeStart->z < group->minBounds.z) {
            continue;
        }
        if (group->maxBounds.z < set->probeStart->z) {
            continue;
        }
        if (set->probeStart->x < group->minBounds.x) {
            continue;
        }
        if (group->maxBounds.x < set->probeStart->x) {
            continue;
        }
        record = group->records;
        found = 0;
        firstRecord = record;
        for (triangleIndex = 0; triangleIndex < group->recordCount; triangleIndex++, record++) {
            if (x3_mapPointOutsideTriangle(set->probeStart, vertices + record->vertexIndex[0],
                                           vertices + record->vertexIndex[1], vertices + record->vertexIndex[2]) == 0) {
                found = 1;
                break;
            }
        }
        if (found == 0) {
            continue;
        }
        set->vertices = group->vertices;
        set->triangleCount = group->recordCount;
        set->planes = group->planes;
        set->records = firstRecord;
        set->kindTable = group->kindTable;
        set->collisionRecord = record;
        if (set->motion != 0) {
            set->origin->x = set->probeStart->x + set->motion->x;
            set->origin->y = set->probeStart->y;
            set->origin->z = set->probeStart->z + set->motion->z;
            distance = x3_mapRecordPlaneDistance(set, record);
            if (distance != MAP_HEIGHT_NONE) {
                x3_mapCheckSubHeightCheck(set, record, distance);
            } else {
                x3_UnduCheckSubCrossCheck(set, set->collisionObject, record);
            }
        } else {
            set->origin->x = set->probeStart->x;
            set->origin->y = set->probeStart->y;
            set->origin->z = set->probeStart->z;
            distance = x3_mapPlaneDistance(set->origin, set->vertices + record->vertexIndex[0],
                                           set->planes + record->planeIndex);
            x3_mapCheckSubHeightCheck(set, record, distance);
        }
        if ((set->collisionObject->bits & 0x100) != 0 && set->collisionRecord != 0) {
            x3_mapPushOriginOutOfRecordEdges(set, set->collisionObject, set->collisionRecord);
        }
        set->origin->x += shift.x;
        set->origin->y += shift.y;
        set->origin->z += shift.z;
        set->hitEdge = 0;
        set->collisionHeight += shift.y;
        set->activeKeepId = group->keepId;
        return 1;
    }
    set->probeStart = &set->start;
    set->origin = &set->end;
    if (set->activeKeepId != 0) {
        set->activeKeepId = 0;
        set->collisionObject->record = 0;
    }
    return 0;
}

/* Sets up the collision object at position and, when a record set is found, snaps position to the nearest triangle. */
void x3_mapBindAndSnapObject(Vector4 *position, MapCollisionObject *collisionObject) {
    if (x3_mapSetupCollisionObject(position, 0, collisionObject) != 0) {
        x3_mapSnapToNearestTriangle(position, collisionObject);
    }
}

/*
 * Probes the collision object along delta, updating position and the object's hit state. Returns the collision height,
 * or MAP_HEIGHT_NONE when nothing was hit.
 */
f32 x3_UnduCheck(Vector4 *position, const Vector4 *delta, MapCollisionObject *object) {
    MapRecordSet *set;
    MapRecord *record;
    f32 distance;
    f32 recordDistance;
    f32 endX;
    f32 endY;
    f32 endZ;
    f32 unitWeight = 1.0f;

    if (mapCurrentBlock == 0 || (object->bits & 0x8000) != 0) {
        if (delta != 0) {
            position->x += delta->x;
            position->y += delta->y;
            position->z += delta->z;
        }
        goto failed;
    }
    set = x3_mapSetupCollisionObject(position, delta, object);
    if (set == 0) {
        goto failed;
    }
    if ((object->bits & 0x200) != 0) {
        if (object->record == 0) {
            if (object->missCount >= 61) {
                x3_mapSnapToNearestTriangle(position, object);
                object->previousRecord = 0;
            } else {
                object->missCount++;
            }
        } else {
            object->missCount = 0;
        }
    }
    if ((object->bits & 0x2000) != 0 && x3_mapMovingFloorProbe(set) != 0) {
        return x3_UnduCheckResultCheck(set, object, position);
    }
    if (object->record == 0 || (object->bits & 0x5000) != 0 || (object->kind & ~0xff) == 0x200) {
        unitWeight = MAP_HEIGHT_NONE;
        set->origin->x = set->probeStart->x;
        set->origin->y = set->probeStart->y;
        set->origin->z = set->probeStart->z;
        x3_mapCheckAll(set);
        distance = x3_UnduCheckResultCheck(set, object, position);
        if (distance == unitWeight) {
            if ((set->collisionObject->bits & 0x20) != 0) {
                x3_mapCheckAllByProbeDistance(set);
            }
            distance = x3_UnduCheckResultCheck(set, object, position);
            if (distance == unitWeight) {
                return distance;
            }
        }
        set->collisionRecord = 0;
        set->collisionHeight = MAP_HEIGHT_NONE;
    }
    if (object->record != 0) {
        record = object->record;
    } else {
        record = object->previousRecord;
    }
    /* The record may belong to another mesh (or be 0): then the probe starts from the first record of this one. */
    if ((uintptr_t)record - (uintptr_t)set->records > (uintptr_t)set->triangleCount * 16) {
        record = set->records;
    }
    endX = set->probeStart->x;
    endY = set->probeStart->y;
    endZ = set->probeStart->z;
    if (set->motion != 0) {
        endX += set->motion->x;
        endY += set->motion->y;
        endZ += set->motion->z;
    }
    set->origin->x = endX;
    set->origin->y = endY;
    set->origin->z = endZ;
    recordDistance = x3_mapRecordPlaneDistance(set, record);
    if (recordDistance != MAP_HEIGHT_NONE) {
        x3_mapCheckSubHeightCheck(set, record, recordDistance);
    } else if (set->motion == 0) {
        x3_mapCheckAll(set);
    } else {
        x3_UnduCheckSubCrossCheck(set, object, record);
        /* PORT: if an actor stands still right on a triangle edge (e.g. spawning at (0, -10, 0) on
         * Merkabah Central Shaft elevator 600 where the grid cell hits tri[134] with a ~1e-7 edge gap),
         * mapCheckAllByProbeDistance above rescued `record` via edge proximity, but a zero-motion
         * CrossCheck cannot cross an edge and drops the hit. Keep the edge-proximity hit when still. */
        if (set->collisionRecord == 0 && (set->collisionObject->bits & 0x20) != 0 && set->motion->x == 0.0f &&
            set->motion->z == 0.0f) {
            recordDistance = x3_UnduCheckSub(set, record);
            if (recordDistance != MAP_HEIGHT_NONE) {
                x3_mapCheckSubHeightCheck(set, record, recordDistance);
            }
        }
    }
    if ((set->collisionObject->bits & 0x800) == 0) {
        x3_mapSweepBlockList(set, record);
    }
    if ((set->collisionObject->bits & 0x100) != 0 && set->collisionRecord != 0) {
        x3_mapPushOriginOutOfRecordEdges(set, set->collisionObject, set->collisionRecord);
    }
    if ((set->collisionObject->bits & 0x400) != 0) {
        distance = x3_UnduCheckResultCheck(set, object, position);
        x3_mapSetKindFromCameraAreas(set);
        return distance;
    }
    return x3_UnduCheckResultCheck(set, object, position);

failed:
    object->unitWeight = unitWeight;
    object->record = 0;
    object->kind = 0;
    object->distance = 0.0f;
    return MAP_HEIGHT_NONE;
}

/* Runs a probe without motion at position with the scratch probe request and record set. */
f32 x3_mapProbeScratchMove(Vector4 *position) {
    MapCollisionObject *probe = &mapScratchMoveProbe;

    x3_mapCollisionObjectInit(probe);
    probe->recordSet = &mapScratchMoveRecordSet;
    return x3_UnduCheck(position, 0, probe);
}

/* Does nothing. */
void x3_mapHookNoop(void) {}

/* Returns 0. */
s32 x3_mapHookReturnZero(void) {
    return 0;
}

/*
 * Walks the grid of the record set's mesh (through its sub-grids) and tests the records of the cell the probe is in.
 * Returns 1 when the cell was handled, 0 when the set has no grid. The tables and the grid records are read from the
 * block file, where they keep their offsets: the mesh and grid tables count from the block, the others from the grid
 * index header.
 */
int x3_mapCheckGridCells(MapRecordSet *set, int flag) {
    const MapGridIndexHeader *header = mapGridIndex;
    const unsigned char *headerBase = (const unsigned char *)header;
    const unsigned int *meshTable = (const unsigned int *)(mapGridBlock + header->meshTable);
    const unsigned int *gridTable = (const unsigned int *)(mapGridBlock + header->gridTable);
    const MapGridRecord *grid;
    const unsigned char *cells;
    const unsigned int *entries;
    unsigned char cellKind;
    const s16 *list;
    MapRecord *record;
    f32 distance;
    unsigned int setIndex;
    int cellX;
    int cellZ;
    int cellIndex;
    int listIndex;
    int kind;

    for (setIndex = 0; setIndex < header->meshCount; setIndex++) {
        if ((const unsigned char *)set->records == mapGridBlock + meshTable[setIndex]) {
            grid = (const MapGridRecord *)(mapGridBlock + gridTable[setIndex]);
            cellX = (int)((set->origin->x - grid->minX) * grid->scaleX);
            cellZ = (int)((set->origin->z - grid->minZ) * grid->scaleZ);
            if (cellX < 0 || cellZ < 0 || cellX >= grid->width || cellZ >= grid->depth) {
                return 1;
            }
            for (;;) {
                cells = headerBase + grid->cellsOffset + header->dataOffset;
                entries = (const unsigned int *)(headerBase + grid->entriesOffset + header->dataOffset);
                cellIndex = cellX * grid->depth + cellZ;
                cellKind = cells[cellIndex];
                if (cellKind == 0xFF) {
                    grid = (const MapGridRecord *)(headerBase + entries[cellIndex] + header->recordsOffset);
                    cellX = (int)((set->origin->x - grid->minX) * grid->scaleX);
                    cellZ = (int)((set->origin->z - grid->minZ) * grid->scaleZ);
                    if (cellX < 0) {
                        cellX = 0;
                    }
                    if (cellX >= grid->width) {
                        cellX = grid->width - 1;
                    }
                    if (cellZ < 0) {
                        cellZ = 0;
                    }
                    if (cellZ >= grid->depth) {
                        cellZ = grid->depth - 1;
                    }
                } else {
                    list = (const s16 *)(headerBase + entries[cellIndex] + header->listsOffset);
                    for (listIndex = 0; listIndex < cellKind; listIndex++, list++) {
                        record = set->records + *list;
                        if (flag != 0) {
                            distance = x3_UnduCheckSub(set, record);
                        } else {
                            distance = x3_mapRecordPlaneDistance(set, record);
                        }
                        if (distance != MAP_HEIGHT_NONE) {
                            kind = record->kind;
                            if (set->kindTable != 0) {
                                kind = set->kindTable[kind].kindCode;
                            }
                            if (kind != 4) {
                                x3_mapCheckSubHeightCheck(set, record, distance);
                            }
                        }
                    }
                    return 1;
                }
            }
        }
    }
    return 0;
}

MapCollisionObject x3_gMapSoundAreaObject;
u64 x3_sbBaseBlockStorage[1296];

char x3_gIdModuleName[4] = "id";
