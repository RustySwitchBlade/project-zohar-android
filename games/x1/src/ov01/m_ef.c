/*
 * OV01 original TU 22: 0x00a337a0..0x00a33f08 (11 functions)
 */
#include "common.h"
#include "m_ef.h"
#include "main/act_1.h"
#include "main/act_2.h"
#include "quadword.h"
#include "engine/zgs_vec.h"
#include "x1_item_key.h"

const char x1_efMEfCheckWorkSizeTheSizeOfHasOverflowedText[64] =
    "MEfCheckWorkSize: The size of %s has overflowed [%d > %d]";

const char x1_efMEfGetActorMatrixActorIsNULLText[40] = "MEfGetActorMatrix: actor is NULL";
const char x1_efMEfGetActorMatrixInvalidPointText[40] = "MEfGetActorMatrix: Invalid point (%d)";
const char x1_efMEfGetActorMatrixPointIsOutOfRangeText[48] = "MEfGetActorMatrix: point is out of range (%d)";

const MEfCornerAngles x1_mefVertex2CornerTable = {{0.0f, 1.5707964f, 4.712389f, 3.1415927f}};

/*
 * Rejects and logs an effect work request whose size exceeds the fixed
 * 0x400-byte work buffer; accepts everything at or below it.
 */
int x1_MEfCheckWorkSize(const char *name, int size) {
    if (size > MEF_WORK_BUFFER_SIZE) {
        x1_MOutputDebugStringWarn(x1_efMEfCheckWorkSizeTheSizeOfHasOverflowedText, name, size, MEF_WORK_BUFFER_SIZE);
        return 0;
    }
    return 1;
}

/*
 * MEfCalcAngle: the pitch/yaw pair that turns "from" towards "to".
 * destination->z and destination->w are those of the constant vector (0,0,0,1).
 * The horizontal distance is the square root of the XZ lengths; the height
 * difference is from - to.
 */
Vector4 *x1_MEfCalcAngle(Vector4 *destination, const Vector4 *from, const Vector4 *to) {
    Vector4 start = zgs_vec_load(from);
    Vector4 end = zgs_vec_load(to);
    Vector4 direction;
    float distanceXZ;

    /* x and z run from "from" to "to", y the other way. The original stored the whole
       working register into direction, so its lane w was whatever the register last held:
       nothing reads direction.w, and it is left out here. */
    direction.x = end.x - start.x;
    direction.z = end.z - start.z;
    direction.y = start.y - end.y;
    distanceXZ = 0.0f + zgs_vec_root(direction.x * direction.x + direction.z * direction.z);
    *destination = zgs_vec_origin();
    destination->x = x1_srsAtan2(direction.y, distanceXZ);
    destination->y = x1_srsAtan2(direction.x, direction.z);
    return destination;
}

/*
 * MEfCalcAngleMatrix: recovers the yaw/pitch pair of matrix from the direction
 * its local -Z axis (0,0,-1,1) is rotated to. out->z and out->w are those of the
 * constant vector (0,0,0,1) and are never overwritten;
 * out->x is pitch, out->y is yaw. MMathCalcAngleMatrix in src/main/m_math.c
 * reads the direction from the matrix's third row instead, so it uses
 * MMathCalcLengthXZ without the negation.
 */
Vector4 *x1_MEfCalcAngleMatrix(Vector4 *out, Matrix4 *matrix) {
    Vector4 direction = zgs_vec_make(0.0f, 0.0f, -1.0f, 1.0f);

    x1_MMathApplyMatrix(&direction, matrix, &direction);
    *out = zgs_vec_origin();
    out->x = x1_srsAtan2(direction.y, -x1_MMathCalcLengthXZ(&direction));
    out->y = x1_srsAtan2(direction.x, direction.z);
    return out;
}

/*
 * MEfGetActorMatrix: the world matrix of one point of an actor. coordinate
 * -1 is the actor's own yaw and position, -2 the same raised to a fixed
 * height of 1.5, and 0..0x27 an accessory joint whose matrix is copied out of
 * the actor's matrix block. Anything else, or no actor, leaves the identity.
 */
Matrix4 *x1_MEfGetActorMatrix(Matrix4 *destination, Actor *x1_actor, u32 coordinate) {
    int joint;

    /* The identity, which the original built by rotating the constant (0,0,0,1) one lane
       per row. */
    zgs_vec_identity(*destination);

    if (x1_actor == 0) {
        x1_MOutputDebugStringWarn(x1_efMEfGetActorMatrixActorIsNULLText);
    } else if (coordinate == MEF_POINT_ACTOR) {
        x1_MMathRotateMatrixY(destination, destination, x1_actor->rotation.y);
        zgs_vec_set_row(*destination, 3, zgs_vec_with_w(zgs_vec_load(&x1_actor->position), 1.0f));
    } else if (coordinate == MEF_POINT_ACTOR_RAISED) {
        x1_MMathRotateMatrixY(destination, destination, x1_actor->rotation.y);
        zgs_vec_set_row(*destination, 3, zgs_vec_with_w(zgs_vec_load(&x1_actor->position), 1.0f));
        (*destination)[3][1] = 1.5f;
    } else if (coordinate < MEF_POINT_ACCESSORY_COUNT) {
        joint = x1_ACT_jointGetAccessories((Actor *)x1_actor, coordinate);
        if (joint < 0) {
            x1_MOutputDebugStringWarn(x1_efMEfGetActorMatrixInvalidPointText, coordinate);
        } else {
            const Matrix4 *jointMatrix = (const Matrix4 *)x1_actor->jointMatrices + joint;

            QuadwordCopyMatrix(destination, jointMatrix);
        }
    } else {
        x1_MOutputDebugStringWarn(x1_efMEfGetActorMatrixPointIsOutOfRangeText, coordinate);
    }
    return destination;
}

/*
 * MEfGetActorCoord: the translation row of MEfGetActorMatrix, with w = 1.
 */
Vector4 *x1_MEfGetActorCoord(Vector4 *destination, Actor *x1_actor, u32 coordinate) {
    Matrix4 matrix;

    x1_MEfGetActorMatrix(&matrix, x1_actor, coordinate);
    zgs_vec_store(destination, zgs_vec_with_w(zgs_vec_row(matrix, 3), 1.0f));
    return destination;
}

/*
 * Binds texture when it is not null, sets the placement matrix, then draws the
 * entry with the model system.
 */
void x1_MEfDrawModel(Matrix4 *place, NmlModel *model, const char *texture) {
    if (texture != 0) {
        x1_nmlModelSetTexture(texture);
    }
    x1_nmlModelSetPlace(place);
    X1_KEY_OWNER(X1_KEY_EFFECT_BATTLE, 0);
    x1_nmlModelEntry(model);
    X1_KEY_OWNER_END();
}

/*
 * Builds the four corners of a square of the given half-size around source, on the camera
 * basis vectors in mefCamParams, as points in the world. The render services project them
 * when the square is drawn and leave the square out when a corner lies outside the view, as
 * the original's clipper did (x1_MGsPutTexturedQuad).
 */
void x1_MEfMake4Vertex(Vector4 *dst, const Vector4 *source, float size) {
    const MEfObjCamParams *cam = &x1_mefCamParams;
    Matrix4 corner;
    Vector4 offset;
    Vector4 *vertex;
    int i;

    /* The four basis rows, all loaded before any is stored. */
    QuadwordCopyMatrixT0(corner, cam->basis);

    /* Put source in the translation row, with that row's w lane 1 rather than
       source's own w. */
    zgs_vec_set_row(corner, 3, zgs_vec_with_w(zgs_vec_load(source), 1.0f));

    vertex = dst;
    for (i = 0; i < 4; i++) {
        /* Clear the offset to the origin with w = 1. */
        offset = zgs_vec_origin();

        offset.x = (i & 2) ? -size : size;
        offset.y = (i & 1) ? -size : size;

        x1_MMathApplyMatrix(&offset, &corner, &offset);
        *vertex = offset;
        vertex++;
    }
}

/*
 * As MEfMake4Vertex, but the corners sit at angleBase plus the per-corner
 * bearings of mefVertex2CornerTable, so the quad need not be axis aligned.
 */
void x1_MEfMake4Vertex2(Vector4 *dst, const Vector4 *source, float size, float angleBase) {
    const MEfObjCamParams *cam = &x1_mefCamParams;
    MEfCornerAngles angleTable;
    Matrix4 corner;
    Vector4 offset;
    Vector4 *vertex;
    float cosine;
    float sine;
    int i;

    angleTable = x1_mefVertex2CornerTable;

    QuadwordCopyMatrixT0(corner, cam->basis);

    zgs_vec_set_row(corner, 3, zgs_vec_with_w(zgs_vec_load(source), 1.0f));

    /* The corners sit on the diagonal, so the radius that reaches the same
       extent as MEfMake4Vertex's axis-aligned square is size times sqrt(2). */
    size = size * 1.414f;

    vertex = dst;
    for (i = 0; i < 4; i++) {
        float angle = angleBase + angleTable.angle[i];

        offset = zgs_vec_origin();

        cosine = zgs_vec_cos(angle);
        offset.x = size * cosine;

        sine = zgs_vec_sin(angle);
        offset.y = size * sine;

        x1_MMathApplyMatrix(&offset, &corner, &offset);
        *vertex = offset;
        vertex++;
    }
}

/*
 * Places a point at a random bearing on the circle of the given radius around
 * center, in the XZ plane, and returns the output pointer.
 */
Vector4 *x1_MEfCalcCircumXZ(Vector4 *out, Vector4 *center, float radius) {
    float angle;
    float cosine;
    float sine;
    Vector4 offset;

    angle = x1_MMathMakeRandom2PI();

    /* Clear offset to the origin with its w lane 1: the constant (0,0,0,1). */
    offset = zgs_vec_origin();

    /* The cosine and sine routines of the vector unit's resident program: the processor
       has no scalar cosine or sine instruction. */
    cosine = zgs_vec_cos(angle);
    offset.x = radius * cosine;

    sine = zgs_vec_sin(angle);
    offset.z = radius * sine;

    /* Translate the point to center. Only xyz is summed, so the w lane is center's. */
    offset = zgs_vec_add_xyz(zgs_vec_load(center), offset);

    QuadwordCopy(out, &offset);
    return out;
}

/*
 * Scatters a point randomly around source, inside the actor-relative XY plane
 * whose orientation is the bearing from actor to source, and returns the
 * output pointer.
 */
Vector4 *x1_MEfScatterXY(Vector4 *out, const Vector4 *source, const Vector4 *x1_actor, float spread) {
    Vector4 angles;
    Matrix4 matrix;
    float cosine;
    float sine;
    float randomAngle;
    float randomLength;

    x1_MEfCalcAngle(&angles, x1_actor, source);
    x1_MMathRotateMatrixYX(&matrix, 0, &angles);

    /* Put actor at the translation row of the matrix, with that row's w lane 1
       rather than actor's own w. */
    zgs_vec_set_row(matrix, 3, zgs_vec_with_w(zgs_vec_load(x1_actor), 1.0f));

    randomAngle = x1_MMathMakeRandom2PI();
    randomLength = spread * x1_MMathMakeRandom();

    /* Clear angles to the origin with w = 1. */
    angles = zgs_vec_origin();

    cosine = zgs_vec_cos(randomAngle);
    angles.x = randomLength * cosine;

    sine = zgs_vec_sin(randomAngle);
    angles.y = randomLength * sine;

    x1_MMathApplyMatrix(out, &matrix, &angles);
    return out;
}

/* Returns the world position of a weapon coordinate: the actor matrix applied to the local position, with w = 1. */
Vector4 *x1_MEfCalcWeaponCoord(Vector4 *destination, const MissileSpawn *weapon) {
    Matrix4 actor_matrix;
    Vector4 local_position;

    local_position.x = weapon->position[0];
    local_position.y = weapon->position[1];
    local_position.z = weapon->position[2];
    local_position.w = weapon->position[3];
    x1_MEfGetActorMatrix(&actor_matrix, (Actor *)weapon->spawn_context2, (u32)weapon->command_flag);
    x1_MMathApplyMatrix(destination, &actor_matrix, &local_position);
    destination->w = 1.0f;
    return destination;
}
