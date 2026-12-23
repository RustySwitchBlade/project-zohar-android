#include "engine/zgs_minimap.h"

#include <math.h>

enum {
    MAP_INSET = 16,
    MAP_SIZE = 128,
    MAP_LEFT = ZR_GAME_WIDTH - MAP_SIZE - MAP_INSET,
    MAP_TOP = MAP_INSET,
    MAP_CENTRE_X = (MAP_LEFT + MAP_SIZE / 2) * 16,
    MAP_CENTRE_Y = (MAP_TOP + MAP_SIZE / 2) * 16,
    MAP_DEPTH = 0xFFFF00,
    MAP_BATCH_SIZE = 192,
};

#define MAP_RGBA(r, g, b, a) ((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(a) << 24))

struct ZgsMinimap {
    ZrFrame *frame;
    Vector4 centre;
    float scale; /* sixteenths of a HUD pixel per game unit */
    float height_range;
    int fill_count, edge_count;
    Zr2dVertex fill[MAP_BATCH_SIZE];
    Zr2dVertex edges[MAP_BATCH_SIZE];
};

bool zgs_minimap_enabled(ZfsSystem *files, const char *path) {
    int priority;

    return files && zfs_mount_priority(files, path, &priority) && priority >= ZFS_OVERRIDE_PRIORITY;
}

static Zr2dVertex map_vertex(int x, int y, uint32_t depth, uint32_t rgba) {
    return (Zr2dVertex){.x = x, .y = y, .z = depth, .rgba = rgba, .q = 1.0f, .fog = 255};
}

static void rectangle(ZrFrame *frame, int x, int y, int width, int height, uint32_t rgba) {
    Zr2dVertex corners[2] = {map_vertex(x * 16, y * 16, MAP_DEPTH, rgba),
                             map_vertex((x + width) * 16, (y + height) * 16, MAP_DEPTH, rgba)};
    zr_2d_sprite(frame, corners);
}

static void arrow(ZrFrame *frame, int x, int y, float heading, float size, uint32_t depth, uint32_t rgba) {
    if (!isfinite(heading))
        return;
    const float s = sinf(heading) * size;
    const float c = cosf(heading) * size;
    Zr2dVertex vertices[3] = {map_vertex(x + (int)(s * 80), y + (int)(c * 80), depth, rgba),
                              map_vertex(x + (int)((c - s) * 48), y - (int)((s + c) * 48), depth, rgba),
                              map_vertex(x - (int)((c + s) * 48), y + (int)((s - c) * 48), depth, rgba)};
    zr_2d_triangles(frame, vertices, 3);
}

void zgs_minimap_marker(ZgsMinimap *map, const Vector4 *position, float heading, int kind) {
    const float dx = (position->x - map->centre.x) * map->scale;
    const float dz = (position->z - map->centre.z) * map->scale;
    const float range = (MAP_SIZE / 2 - 3) * 16;
    const uint32_t colour = kind == ZGS_MINIMAP_ENEMY ? MAP_RGBA(255, 255, 0, 128) : MAP_RGBA(0, 255, 0, 128);

    if (fabsf(position->y - map->centre.y) <= map->height_range && fabsf(dx) <= range && fabsf(dz) <= range)
        arrow(map->frame, MAP_CENTRE_X + (int)dx, MAP_CENTRE_Y + (int)dz, heading, 0.8f, MAP_DEPTH + 3, colour);
}

static bool axis_visible(float a, float b, float c, float extent) {
    return isfinite(a) && isfinite(b) && isfinite(c) && !(a < -extent && b < -extent && c < -extent) &&
           !(a > extent && b > extent && c > extent);
}

static int project(float offset, float scale) {
    /* Leave off-panel vertices for the scissor, while bounding the float-to-integer conversion. */
    return (int)fminf(fmaxf(offset * scale, -32768.0f), 32768.0f);
}

void zgs_minimap_floor(ZgsMinimap *map, const Vector4 *a, const Vector4 *b, const Vector4 *c, unsigned blocked_edges) {
    const Vector4 *corners[] = {a, b, c};
    const float radius = MAP_SIZE * 8 / map->scale;
    int x[3], y[3];

    if (!axis_visible(a->x - map->centre.x, b->x - map->centre.x, c->x - map->centre.x, radius) ||
        !axis_visible(a->y - map->centre.y, b->y - map->centre.y, c->y - map->centre.y, map->height_range) ||
        !axis_visible(a->z - map->centre.z, b->z - map->centre.z, c->z - map->centre.z, radius))
        return;

    for (int i = 0; i < 3; i++) {
        x[i] = MAP_CENTRE_X + project(corners[i]->x - map->centre.x, map->scale);
        y[i] = MAP_CENTRE_Y + project(corners[i]->z - map->centre.z, map->scale);
        map->fill[map->fill_count++] = map_vertex(x[i], y[i], MAP_DEPTH + 1, MAP_RGBA(66, 104, 119, 128));
    }
    if (map->fill_count == MAP_BATCH_SIZE) {
        zr_2d_triangles(map->frame, map->fill, map->fill_count);
        map->fill_count = 0;
    }
    for (int edge = 0; edge < 3; edge++) {
        if (!(blocked_edges & (1u << edge)))
            continue;
        const int next = (edge + 1) % 3;
        const uint32_t rgba = MAP_RGBA(142, 197, 211, 128);
        map->edges[map->edge_count++] = map_vertex(x[edge], y[edge], MAP_DEPTH + 2, rgba);
        map->edges[map->edge_count++] = map_vertex(x[next], y[next], MAP_DEPTH + 2, rgba);
        if (map->edge_count == MAP_BATCH_SIZE) {
            zr_2d_lines(map->frame, map->edges, map->edge_count);
            map->edge_count = 0;
        }
    }
}

void zgs_minimap_draw(ZrFrame *frame, const Vector4 *leader, float heading, float world_scale, ZgsMinimapEmit emit,
                      const void *user) {
    if (!frame || !leader || !emit || !(world_scale > 0.0f) || !isfinite(world_scale))
        return;
    const uint32_t border = MAP_RGBA(115, 156, 169, 104);
    ZgsMinimap map = {
        .frame = frame, .centre = *leader, .scale = 32.0f / world_scale, .height_range = 2.5f * world_scale};
    ZrState state;

    zr_state_default(&state);
    state.blend = ZR_BLEND_NORMAL;
    state.depth_test = ZR_DEPTH_GREATER;
    state.depth_write = 1;
    zr_2d_set_state(frame, &state);
    rectangle(frame, MAP_LEFT, MAP_TOP, MAP_SIZE, 1, border);
    rectangle(frame, MAP_LEFT, MAP_TOP + MAP_SIZE - 1, MAP_SIZE, 1, border);
    rectangle(frame, MAP_LEFT, MAP_TOP + 1, 1, MAP_SIZE - 2, border);
    rectangle(frame, MAP_LEFT + MAP_SIZE - 1, MAP_TOP + 1, 1, MAP_SIZE - 2, border);
    rectangle(frame, MAP_LEFT + 1, MAP_TOP + 1, MAP_SIZE - 2, MAP_SIZE - 2, MAP_RGBA(12, 24, 34, 102));
    state.scissor_enable = 1;
    state.scissor[0] = MAP_LEFT + 1;
    state.scissor[1] = MAP_TOP + 1;
    state.scissor[2] = MAP_SIZE - 2;
    state.scissor[3] = MAP_SIZE - 2;
    zr_2d_set_state(frame, &state);

    emit(&map, user);
    zr_2d_triangles(frame, map.fill, map.fill_count);
    zr_2d_lines(frame, map.edges, map.edge_count);
    arrow(frame, MAP_CENTRE_X, MAP_CENTRE_Y, heading, 1.0f, MAP_DEPTH + 4, MAP_RGBA(255, 255, 255, 128));
}
