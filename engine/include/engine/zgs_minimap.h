/* The field minimap's drawing, shared by the game modules. The caller supplies the visible
 * floor triangles and markers in world coordinates. */
#ifndef ZGS_MINIMAP_H
#define ZGS_MINIMAP_H

#include "engine/zgs_types.h"
#include "zohar/zfs.h"
#include "zohar/zr.h"

typedef struct ZgsMinimap ZgsMinimap;
typedef void (*ZgsMinimapEmit)(ZgsMinimap *map, const void *user);

enum { ZGS_MINIMAP_CHARACTER, ZGS_MINIMAP_ENEMY };

/* A marker in the project data pack is overridden only when a mod is active. */
bool zgs_minimap_enabled(ZfsSystem *files, const char *path);

/* Draw into the interface layer with the right anchor applied. world_scale is the number of
 * game units per metre. The leader stays at the centre, with -Z up and +X to the right. */
void zgs_minimap_draw(ZrFrame *frame, const Vector4 *leader, float heading, float world_scale, ZgsMinimapEmit emit,
                      const void *user);

/* Bit i of blocked_edges marks the edge from corner i to corner (i + 1) % 3. */
void zgs_minimap_floor(ZgsMinimap *map, const Vector4 *a, const Vector4 *b, const Vector4 *c, unsigned blocked_edges);
void zgs_minimap_marker(ZgsMinimap *map, const Vector4 *position, float heading, int kind);

#endif
