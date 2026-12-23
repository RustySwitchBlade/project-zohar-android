#ifndef INCLUDE_OV01_M_EF_H
#define INCLUDE_OV01_M_EF_H

#include "shared.h"

#include "main/act_1.h"
#include "main/nml_model_set.h"
#include "main/sc_get.h"

/* Actor origin, raised origin, or an accessory coordinate selector. */
typedef enum MEfActorPoint {
    MEF_POINT_ACTOR = -1,
    MEF_POINT_ACTOR_RAISED = -2,
    MEF_POINT_ACCESSORY_COUNT = 0x28
} MEfActorPoint;

/* The actor argument is the Actor record itself (its rotation, position and joint matrices are read). */
extern Matrix4 *x1_MEfGetActorMatrix(Matrix4 *destination, Actor *x1_actor, u32 coordinate);
extern Vector4 *x1_MEfGetActorCoord(Vector4 *destination, Actor *x1_actor, u32 coordinate);

/* A weapon point: an actor, one of its points (MEfActorPoint) and a position in that
 * point's space, passed as a MissileSpawn record. */
extern Vector4 *x1_MEfCalcWeaponCoord(Vector4 *destination, const MissileSpawn *weapon);

/* Functions and data used by other translation units. */
extern int x1_MEfCheckWorkSize(const char *name, int size);
extern Vector4 *x1_MEfCalcAngle(Vector4 *destination, const Vector4 *from, const Vector4 *to);
extern Vector4 *x1_MEfCalcAngleMatrix(Vector4 *out, Matrix4 *matrix);
/* Draws a model of the model library at the place matrix, with texture when it is not null. */
extern void x1_MEfDrawModel(Matrix4 *place, NmlModel *model, const char *texture);
extern void x1_MEfMake4Vertex(Vector4 *dst, const Vector4 *source, float size);
extern void x1_MEfMake4Vertex2(Vector4 *dst, const Vector4 *source, float size, float angleBase);
extern Vector4 *x1_MEfCalcCircumXZ(Vector4 *out, Vector4 *center, float radius);
extern Vector4 *x1_MEfScatterXY(Vector4 *out, const Vector4 *source, const Vector4 *actor, float spread);

#endif /* INCLUDE_OV01_M_EF_H */
