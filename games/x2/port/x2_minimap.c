#include "x2_minimap.h"

#include "engine/zgs_minimap.h"
#include "main/msg_state.h"
#include "main/nml_model_set.h"
#include "main/undulate.h"
#include "main/xenoActor.h"
#include "main/ytachi_test.h"
#include "x2_autosave.h"
#include "x2_frame.h"

enum { FLOOR_GROUP = 0x100, DRAW_AFTER_SCENE = 10, ACTOR_HIDDEN = 4 };

static bool enabled;

void x2_minimap_init(ZfsSystem *files) {
    enabled = zgs_minimap_enabled(files, "zohar\\x2\\field-minimap.txt");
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

    for (int i = 0; i < MAP_RECORD_COUNT; i++) {
        const UwamonoRecord *record = &x2_uwamonoRecords[i];
        const XenoActor *actor = record->body.actor;
        const UwamonoState *enemy = record->body.motions;

        if (i == x2_uwamonoCurrentIndex || record->kind != MAP_KIND_ACTOR || !actor ||
            (actor->drawFlags & ACTOR_HIDDEN))
            continue;
        zgs_minimap_marker(map, &actor->position, actor->rotation.y,
                           enemy && enemy->owner == i ? ZGS_MINIMAP_ENEMY : ZGS_MINIMAP_CHARACTER);
    }
}

static void draw_minimap(void *user) {
    const UwamonoRecord *leader = user;
    const XenoActor *actor = leader->body.actor;
    if (!actor)
        return;
    const MapFixupEntry *floor = actor->collision.block;
    const int anchor = x2_frame_anchor();

    if (!floor)
        floor = x2_UnduDataGetHeader(FLOOR_GROUP, -1);
    if (!floor || !floor->records || !floor->vertices || !floor->recordCount)
        return;
    x2_frame_layer_begin(ZR_LAYER_INTERFACE);
    x2_frame_anchor_set(ZR_ANCHOR_RIGHT);
    zgs_minimap_draw(x2_frame_current(), &actor->position, actor->rotation.y, leader->form > 1.0f ? 5.0f : 1.0f,
                     emit_minimap, floor);
    x2_frame_anchor_set(anchor);
    x2_frame_layer_end();
}

void x2_minimap_queue(void) {
    if (!enabled || x2_autosave_wait_reason() || x2_msgWindowInUse() ||
        (unsigned)x2_uwamonoCurrentIndex >= MAP_RECORD_COUNT)
        return;
    UwamonoRecord *leader = &x2_uwamonoRecords[x2_uwamonoCurrentIndex];

    if (leader->body.actor && !(leader->body.actor->drawFlags & ACTOR_HIDDEN))
        x2_nmlModelDirectDraw(DRAW_AFTER_SCENE, draw_minimap, leader);
}
