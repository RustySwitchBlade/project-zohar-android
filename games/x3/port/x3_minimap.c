#include "x3_minimap.h"

#include "engine/zgs_minimap.h"
#include "main/gameLoop.h"
#include "main/nml_model_set.h"
#include "main/rg_dispmodel.h"
#include "main/undulate.h"
#include "x3_autosave.h"
#include "x3_frame.h"

enum { FLOOR_GROUP = 0x100, DRAW_AFTER_SCENE = 10, UNIT_PERSON = 2, UNIT_CAST = 4 };

static bool enabled;

void x3_minimap_init(ZfsSystem *files) {
    enabled = zgs_minimap_enabled(files, "zohar\\x3\\field-minimap.txt");
}

static bool walkable(const MapFixupEntry *floor, const MapRecord *record) {
    const unsigned kind = floor->kindTable ? (unsigned)floor->kindTable[record->kind].kindCode : record->kind;

    return kind != 4 && (kind & 0xFFFFFF0Fu) != 3u;
}

static void emit_minimap(ZgsMinimap *map, const void *user) {
    const MapFixupEntry *floor = user;

    for (int i = 0; i < floor->recordCount; i++) {
        const MapRecord *record = &floor->records[i];
        unsigned blocked = 0;

        if (!walkable(floor, record))
            continue;
        for (int edge = 0; edge < 3; edge++) {
            const int neighbour = record->neighbour[edge];
            if (neighbour < 0 || neighbour >= floor->recordCount || !walkable(floor, &floor->records[neighbour]))
                blocked |= 1u << edge;
        }
        zgs_minimap_floor(map, &floor->vertices[record->vertexIndex[0]], &floor->vertices[record->vertexIndex[1]],
                          &floor->vertices[record->vertexIndex[2]], blocked);
    }

    for (RgDispModel *unit = x3_RgDispModelNextByKind(UNIT_PERSON | UNIT_CAST, 0); unit;
         unit = x3_RgDispModelNextByKind(UNIT_PERSON | UNIT_CAST, unit)) {
        const XenoActor *actor = unit->actor;

        if (!actor || (actor->drawFlags & ACTOR_STATE_HIDDEN))
            continue;
        zgs_minimap_marker(map, &actor->position, actor->rotation.y,
                           (unit->spawnKind & UNIT_CAST) && unit->block.castCharacter.sourceId >= 0
                               ? ZGS_MINIMAP_ENEMY
                               : ZGS_MINIMAP_CHARACTER);
    }
}

static void draw_minimap(void *user) {
    const XenoActor *actor = user;
    const MapFixupEntry *floor = actor->collision->block;
    const int anchor = x3_frame_anchor();
    const float world_scale =
        x3_gGameLoopRuntimeStorage.scaleObject != 0 && x3_gGameLoopRuntimeStorage.scale16C > 1.0f ? 5.0f : 1.0f;

    if (!floor)
        floor = x3_mapRecordGroupFind(FLOOR_GROUP, -1);
    if (!floor || !floor->records || !floor->vertices || !floor->recordCount)
        return;
    x3_frame_layer_begin(ZR_LAYER_INTERFACE);
    x3_frame_anchor_set(ZR_ANCHOR_RIGHT);
    zgs_minimap_draw(x3_frame_current(), &actor->position, actor->rotation.y, world_scale, emit_minimap, floor);
    x3_frame_anchor_set(anchor);
    x3_frame_layer_end();
}

void x3_minimap_queue(void) {
    if (!enabled || x3_autosave_wait_reason())
        return;
    const RgDispModel *leader = x3_RgDispModelFindByKey(0);

    if (leader && leader->actor && !(leader->actor->drawFlags & ACTOR_STATE_HIDDEN))
        x3_nmlModelDirectDraw(DRAW_AFTER_SCENE, draw_minimap, leader->actor);
}
