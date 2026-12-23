#include "x1_minimap.h"

#include "common.h"
#include "main/Undulate.h"
#include "x1_field_screens.h"
#include "zohar/zfs.h"

#include <math.h>

int x1_minimap_enabled(void) {
    const ZGameRunArgs *session = x1_frame_session();
    int priority;

    return session != 0 && session->files != 0 &&
           zfs_mount_priority(session->files, "zohar\\x1\\field-minimap.txt", &priority) &&
           priority >= ZFS_OVERRIDE_PRIORITY;
}

typedef struct MinimapMeshDraw {
    int edges_only;
    ZrFrame *frame;
    const MinimapView *view;
    u32 depth;
    u32 floor_rgba;
    u32 edge_rgba;
    int fill_count, edge_count;
    Zr2dVertex fill[MINIMAP_BATCH_SIZE];
    Zr2dVertex edges[MINIMAP_BATCH_SIZE];
} MinimapMeshDraw;

static int project(float offset) {
    return (int)fminf(fmaxf(offset * MINIMAP_WORLD_SCALE, -32768.0f), 32768.0f);
}

static void MinimapDrawTriangle(void *user, const UnduDebugTriangle *triangle) {
    MinimapMeshDraw *draw = user;
    const MinimapView *view = draw->view;
    const float radius = (MINIMAP_SIZE * 8) / MINIMAP_WORLD_SCALE;
    const float centre[3] = {view->x, view->y, view->z};
    const float range[3] = {radius, MINIMAP_HEIGHT_RANGE, radius};
    int x[3], y[3];

    if (triangle->attribute & 7) {
        return;
    }
    /* Reject triangles wholly outside the panel or on another level. The scissor clips
     * triangles that straddle the edge of the panel. */
    for (int axis = 0; axis < 3; axis++) {
        const float a = triangle->corner[0][axis] - centre[axis];
        const float b = triangle->corner[1][axis] - centre[axis];
        const float c = triangle->corner[2][axis] - centre[axis];
        if (!isfinite(a) || !isfinite(b) || !isfinite(c) ||
            (a < -range[axis] && b < -range[axis] && c < -range[axis]) ||
            (a > range[axis] && b > range[axis] && c > range[axis])) {
            return;
        }
    }

    for (int corner = 0; corner < 3; corner++) {
        x[corner] = MINIMAP_CENTRE_X * 16 + project(triangle->corner[corner][0] - view->x);
        y[corner] = MINIMAP_CENTRE_Y * 16 + project(triangle->corner[corner][2] - view->z);
    }
    if (!draw->edges_only) {
        for (int i = 0; i < 3; i++)
            x1_screen_vertex_local(&draw->fill[draw->fill_count++], x[i], y[i], draw->depth, draw->floor_rgba, 0, 0);
        if (draw->fill_count == MINIMAP_BATCH_SIZE) {
            zr_2d_triangles(draw->frame, draw->fill, draw->fill_count);
            draw->fill_count = 0;
        }
        if (view->fade < 128)
            return;
    }
    for (int edge = 0; edge < 3; edge++) {
        /* Interior triangle seams do not mark a boundary. Draw blocked edges from
         * the walkable side, even when the collision triangle normally owns the edge. */
        if (!(triangle->open & (1 << edge)) && !(triangle->neighbor_attribute[edge] & 7)) {
            continue;
        }
        const int next = (edge + 1) % 3;
        x1_screen_vertex_local(&draw->edges[draw->edge_count++], x[edge], y[edge], draw->depth + 1, draw->edge_rgba,
                               0.0f, 0.0f);
        x1_screen_vertex_local(&draw->edges[draw->edge_count++], x[next], y[next], draw->depth + 1, draw->edge_rgba,
                               0.0f, 0.0f);
        if (draw->edge_count == MINIMAP_BATCH_SIZE) {
            zr_2d_lines(draw->frame, draw->edges, draw->edge_count);
            draw->edge_count = 0;
        }
    }
}

static void MinimapRectangle(ZrFrame *frame, int left, int top, int width, int height, u32 depth, u32 rgba) {
    Zr2dVertex corners[2];
    x1_screen_vertex_local(&corners[0], left * 16, top * 16, depth, rgba, 0.0f, 0.0f);
    x1_screen_vertex_local(&corners[1], (left + width) * 16, (top + height) * 16, depth, rgba, 0.0f, 0.0f);
    zr_2d_sprite(frame, corners);
}

void x1_minimap_draw(ZrFrame *frame, const MinimapView *view, uint32_t depth) {
    const LayoutHeader *floor = x1_UnduDataGetHeader(MINIMAP_WALK_LIST, UNDU_HEADER_DIRECT);
    ZrState state;
    MinimapMeshDraw mesh;

    /* A null ground header means the default walk mesh. Only use a selected header
     * that still belongs to this map's walk list. */
    for (unsigned int i = 1; view->floor != 0 && floor != view->floor && i <= UNDU_HEADER_INDEX_MASK; i++) {
        const LayoutHeader *candidate = x1_UnduDataGetHeader(MINIMAP_WALK_LIST, UNDU_HEADER_DIRECT | i);
        if (candidate == 0) {
            break;
        }
        if (candidate == view->floor) {
            floor = candidate;
        }
    }

    zr_state_default(&state);
    state.blend = ZR_BLEND_NORMAL;
    state.depth_test = ZR_DEPTH_GREATER;
    state.depth_write = 1;
    zr_2d_set_state(frame, &state);
    const u32 border = x1_screen_rgba(115, 156, 169, 104 * view->fade / 128);
    MinimapRectangle(frame, MINIMAP_LEFT, MINIMAP_TOP, MINIMAP_SIZE, 1, depth, border);
    MinimapRectangle(frame, MINIMAP_LEFT, MINIMAP_TOP + MINIMAP_SIZE - 1, MINIMAP_SIZE, 1, depth, border);
    MinimapRectangle(frame, MINIMAP_LEFT, MINIMAP_TOP + 1, 1, MINIMAP_SIZE - 2, depth, border);
    MinimapRectangle(frame, MINIMAP_LEFT + MINIMAP_SIZE - 1, MINIMAP_TOP + 1, 1, MINIMAP_SIZE - 2, depth, border);
    MinimapRectangle(frame, MINIMAP_LEFT + 1, MINIMAP_TOP + 1, MINIMAP_SIZE - 2, MINIMAP_SIZE - 2, depth,
                     x1_screen_rgba(12, 24, 34, 102 * view->fade / 128));

    state.scissor_enable = 1;
    state.scissor[0] = MINIMAP_LEFT + 1;
    state.scissor[1] = MINIMAP_TOP + 1;
    state.scissor[2] = MINIMAP_SIZE - 2;
    state.scissor[3] = MINIMAP_SIZE - 2;
    zr_2d_set_state(frame, &state);
    mesh.edges_only = 0;
    mesh.frame = frame;
    mesh.view = view;
    mesh.depth = depth + 2;
    mesh.floor_rgba = x1_screen_rgba(66, 104, 119, view->fade);
    mesh.edge_rgba = x1_screen_rgba(142, 197, 211, view->fade);
    mesh.fill_count = mesh.edge_count = 0;
    x1_UnduDebugMesh(floor, MinimapDrawTriangle, &mesh);
    zr_2d_triangles(frame, mesh.fill, mesh.fill_count);
    /* During fades every translucent fill must land before any higher-depth edge. */
    if (view->fade < 128) {
        mesh.edges_only = 1;
        x1_UnduDebugMesh(floor, MinimapDrawTriangle, &mesh);
    }
    zr_2d_lines(frame, mesh.edges, mesh.edge_count);
}
