#ifndef X1_MINIMAP_H
#define X1_MINIMAP_H

#include "zohar/zr.h"

/* Positions within the 512-by-448 HUD. The right anchor also moves the scissor in widescreen. */
enum {
    MINIMAP_LEFT = 368,
    MINIMAP_TOP = 16,
    MINIMAP_SIZE = 128,
    MINIMAP_CENTRE_X = MINIMAP_LEFT + MINIMAP_SIZE / 2,
    MINIMAP_CENTRE_Y = MINIMAP_TOP + MINIMAP_SIZE / 2,
    MINIMAP_MARKER_RANGE = (MINIMAP_SIZE / 2 - 3) * 16,
    MINIMAP_BATCH_SIZE = 192,
};
#define MINIMAP_WORLD_SCALE 32.0f /* 2 HUD pixels per world unit, in sixteenths of a pixel */
#define MINIMAP_HEIGHT_RANGE 2.5f
#define MINIMAP_WALK_LIST 0

typedef struct MinimapView {
    const struct LayoutHeader *floor;
    float x, y, z;
    unsigned int fade;
} MinimapView;

int x1_minimap_enabled(void);
void x1_minimap_draw(ZrFrame *frame, const MinimapView *view, uint32_t depth);

#endif
