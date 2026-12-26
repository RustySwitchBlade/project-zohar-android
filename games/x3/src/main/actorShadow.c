#include "common.h"
#include "shared.h"
#include "main/xenoActor.h"

#include "x3_frame.h"

/* Upper part of the XenoActorUnpack text: the dispatcher of the actor shadows. Its jump table is its own read-only
 * run, so it is a separate object. */

void x3_DrawCircleShadow(XenoActor *actor);
void x3_DrawZeldaShadow(XenoActor *actor);
void x3_DrawDropCircle(XenoActor *actor);
void x3_DrawDropShadow(XenoActor *actor);
/* Marks the model pack as a caster of the render services' own shadows for this frame (main/pxy_packet_state.c). */
void x3_pxyMarkShadowCaster(const void *modelPack);

/* Draws the actor's shadow by its shadow kind: 4 and every kind from 10 up a circle shadow, 5 a Zelda shadow, 6 a drop
 * circle and 7 a drop shadow. Kinds 0-3, 8 and 9 have none. */
void x3_actorDrawShadowByType(XenoActor *actor) {
    if (actor->jointMatrices == 0) {
        return;
    }
    /* With the render services' own shadows the actor's model casts its shadow from its geometry. */
    if (x3_frame_dynamic_shadows()) {
        /* Attached child actors (weapons, shields, accessories) share their parent's batch and
         * follow its shadow casting via batch_root_packet() in pxy_packet_state.c. */
        if (actor->parent != 0)
            return;
        switch (actor->shadowKind) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 8:
        case 9: break;
        default: x3_pxyMarkShadowCaster(actor->rsrc[XAct_Rsrc_MDL]); break;
        }
        return;
    }
    switch (actor->shadowKind) {
    case 0:
    case 1:
    case 2:
    case 3:
    case 8:
    case 9: break;
    case 4:
    default: x3_DrawCircleShadow(actor); break;
    case 5: x3_DrawZeldaShadow(actor); break;
    case 6: x3_DrawDropCircle(actor); break;
    case 7: x3_DrawDropShadow(actor); break;
    }
}

/* Empty function with no callers; its camera name does not belong to the shadow code. */
void x3_actorShadowEmpty(void) {}
