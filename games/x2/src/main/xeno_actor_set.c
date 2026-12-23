#include "common.h"
#include "shared.h"
#include "main/xgl_cur_matrix.h"
#include "main/xgl_cur_mul.h"
#include "main/game_camera.h"
#include "main/xenoActor.h"
#include "main/xeno_actor_set.h"

#define XENO_CHANNEL_BIT80 0x80 /* channel flag bit set here; its role is not recovered */
#define CFE_DIR_COUNT 9         /* directions 0..8 index cfeDirOffsetTable */

extern float x2_cfeDirOffsetTable[10][2];

/* Damps the actor's focus pair toward the table offset of direction dir (0..8); the focus-locked draw flag is set
 * unless both results are zero. */
void x2_cfeDampDirOffset(struct XenoActor *actor, int dir) {
    if (dir < CFE_DIR_COUNT) {
        actor->focusX = actor->focusX * 0.9f + x2_cfeDirOffsetTable[dir][0] * 0.1f;
        actor->focusY = actor->focusY * 0.9f + x2_cfeDirOffsetTable[dir][1] * 0.1f;
        if (actor->focusX != 0.0f || actor->focusY != 0.0f) {
            actor->drawFlags |= XENO_DRAW_FOCUS_LOCKED;
        } else {
            actor->drawFlags &= ~XENO_DRAW_FOCUS_LOCKED;
        }
    }
}

/* Builds the current matrix from the table's translation, rotations Z/Y/X and scale, then applies it to the point
 * stored in out. */
int x2_XenoActorGetHrcPoint(struct XenoActor *actor, Vector4 *out) {
    XenoHrc *table = actor->pHrcData;
    XenoTransform *transform;

    if (table == 0) {
        return 0;
    }
    transform = &table->transform;
    x2_xglCurSetTranslate((const Vector4 *)transform->translation);
    x2_xglCurMulRotateZ(transform->rotationZ);
    x2_xglCurMulRotateY(transform->rotationY);
    x2_xglCurMulRotateX(transform->rotationX);
    x2_xglCurMulScaleXYZ(transform->scale);
    out->x = transform->point[0];
    out->y = transform->point[1];
    out->z = transform->point[2];
    out->w = 1.0f;
    x2_xglCurApplyVector(out, out);
    return 1;
}

/* Sets XENO_CHANNEL_BIT80 of the channel block flag word. */
void x2_XenoActorSetChannelFlag80(struct XenoActor *actor) {
    actor->motion[0].flags |= XENO_CHANNEL_BIT80;
}

/* Stores the state word that XenoActorDrawMotion reads and clears. */
void x2_XenoActorSetState(struct XenoActor *actor, void (*state)(int, int)) {
    actor->state = state;
}

/* Data of this TU: the focus offset per direction, ten (x, y) pairs as the original stores them. */
float x2_cfeDirOffsetTable[10][2] = {{0.0f, 0.0f},
                                  {0.0f, -0.100000001f},
                                  {0.0f, 0.150000006f},
                                  {0.100000001f, 0.0f},
                                  {-0.100000001f, 0.0f},
                                  {0.100000001f, -0.100000001f},
                                  {-0.100000001f, -0.100000001f},
                                  {0.100000001f, 0.150000006f},
                                  {-0.100000001f, 0.150000006f},
                                  {0.0f, 0.0f}};
