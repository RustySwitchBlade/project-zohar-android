#include "main/field_step.h"
#include "common.h"
#include "shared.h"

#include "main/act_1.h"
#include "main/enemy_1.h"
#include "main/maptbl.h"
#include "main/game_camera.h"
#include "main/game_loop_state.h"
#include "main/nml_model_set.h"
#include "main/Undulate.h"
#include "main/xgl_2.h"
#include "main/game_defocus.h"
#include "main/xgl_camera.h"
#include "main/xgl_thread.h"
#include "quadword.h"
#include "engine/zgs_vec.h"
#include "engine/zgs_console_float.h"
#include "x1_frame.h"

#define MoveHokanStateFlag (x1_GameLoopState.camera_flags)

/* Probe limit for the Undu floor queries (UnduParam.limit). */
#define UNDU_PROBE_LIMIT 1000.0f

/* Player ground attribute (UnduParam.attribute) that selects a camera index:
 * bits 27-29 equal 2, bits 20-26 hold the CF camera index minus one. */
#define UNDU_ATTR_CAMERA_MASK 0x38000000
#define UNDU_ATTR_CAMERA_SELECT 0x20000000
#define UNDU_ATTR_CAMERA_SHIFT 20
#define UNDU_ATTR_CAMERA_INDEX_MASK 0x7f

/* While the player's enemy-work state is in [3, 3 + 5) the camera mode is frozen. */
#define CAMERA_ENEMY_STATE_FIRST 3
#define CAMERA_ENEMY_STATE_COUNT 5

/* Height above the target's feet the camera looks at; actors with an id from
 * CAMERA_LARGE_ACTOR_ID up get the larger offset. */
#define CAMERA_CENTER_HEIGHT 1.2f
#define CAMERA_CENTER_HEIGHT_LARGE 3.0f
#define CAMERA_LARGE_ACTOR_ID 1618

/* Pedestal camera sub-mode, stored in definition->parameters.pedestal[3]. */
#define CAMERA_PEDESTAL_LOOK_AT_FIXED 0
#define CAMERA_PEDESTAL_LOOK_AT_TARGET 1
#define CAMERA_PEDESTAL_ROTATION_FIXED 2

/* Maximum number of floor triangles CameraType0 steps through along the line of sight. */
#define CAMERA_EDGE_WALK_MAX 0x100

/* Frames GameCamera waits at start (CameraWork.initial_wait). */
#define CAMERA_INITIAL_WAIT 40

/* facing_angle stand-in when the target has no facing. */
#define CAMERA_NO_FACING 100.0f

/* MoveHokan snaps instead of interpolating beyond this distance. */
#define CAMERA_HOKAN_MAX_DISTANCE 100.0f

/* Closest the camera may sit to its look-at point (angles.values[3]). */
#define CAMERA_MIN_DISTANCE 0.4f

/* Defocus layer color: gray 0x80 with alpha 0x40. */
#define CAMERA_DEFOCUS_COLOR 0x40808080

/* UnduDataGetHeader map_index values: the header set holding the camera
 * floor meshes, and the header group the player ground probe reads. */
#define UNDU_HEADER_CAMERA_FLOOR 0x100
#define UNDU_HEADER_CAMERA_GROUND 0x302

/* The view block of a studio camera starts this far into StudioCamera. */
#define CAMERA_VIEW_OFFSET 0x90

/* Defaults GameCameraReset gives every CF camera definition. */
#define CAMERA_DEFAULT_PERSPECTIVE 0.69813174f /* 40 degrees */
#define CAMERA_DEFAULT_PITCH -0.3926991f       /* -22.5 degrees */
#define CAMERA_DEFAULT_DISTANCE 3.0f
#define CAMERA_DEFAULT_INTERPOLATION 0.03f
#define CAMERA_DEFAULT_OFFSET_RATE 0.05f
#define CAMERA_DEFAULT_OFFSET_FIRST_FRAMES 15
#define CAMERA_DEFAULT_OFFSET_SECOND_FRAMES 60

/* The side of p against the floor edge from q to r, summed by the console's adder (R8 of
 * zgs_console_float.h): a look-at point on a shared edge of two floor triangles then takes the
 * same path through the floor as on the console. */
#define FLOOR_DETERMINANT(px, pz, qx, qz, rx, rz) zgs_console_orient((px), (pz), (qx), (qz), (rx), (rz))

/* The view block of the studio camera record, from StudioCamera + 0x90. */
typedef struct CameraView {
    unsigned char unmodeled_00[4];
    float perspective; /* +0x04 */
    unsigned char unmodeled_08[8];
    Vector4 rotation; /* +0x10 */
    unsigned char unmodeled_20[0x20];
    Vector4 position; /* +0x40 */
    unsigned char unmodeled_50[0x30];
    Vector4 focus;   /* +0x80 */
    Vector4 look_at; /* +0x90 */
} CameraView;

_Static_assert(__builtin_offsetof(StudioCamera, fov) == CAMERA_VIEW_OFFSET + __builtin_offsetof(CameraView, perspective),
               "the camera view lies over StudioCamera");
_Static_assert(__builtin_offsetof(StudioCamera, rotation) == CAMERA_VIEW_OFFSET + __builtin_offsetof(CameraView, rotation),
               "the camera view lies over StudioCamera");
_Static_assert(__builtin_offsetof(StudioCamera, position) == CAMERA_VIEW_OFFSET + __builtin_offsetof(CameraView, position),
               "the camera view lies over StudioCamera");
_Static_assert(CAMERA_VIEW_OFFSET + sizeof(CameraView) <= sizeof(StudioCamera), "the camera view lies over StudioCamera");

/*
 * The work area of one camera update. The original kept it at the start of
 * the scratchpad. It is a static record here, which also keeps the values
 * that one update leaves for the next.
 */
struct CameraWork {
    CfCameraDefinition *definition; /* +0x00 */
    StudioCamera *studio;           /* +0x04 */
    const Actor *target;            /* +0x08 */
    struct CameraView *view;        /* +0x0c */
    int initial_wait;               /* +0x10 */
    unsigned char unmodeled_14[8];
    unsigned char previous_mode;  /* +0x1c */
    unsigned char previous_index; /* +0x1d */
    unsigned char unmodeled_1e;
    unsigned char reserved_1f; /* +0x1f */
    Vector4 look_at;           /* +0x20 */
    Vector4 position;          /* +0x30 */
    float matrix[4][4] __attribute__((aligned(16)));
    union {
        float translation[4];
        Vector4 translation_vector;
    };
    Vector4 position_delta; /* +0x90 */
    Vector4 probe_delta;    /* +0xa0 */
    Vector4 look_at_delta;  /* +0xb0 */
    int screen[4];          /* +0xc0 */
    struct {
        int unmodeled_00[2];
        int depth; /* +0x08 */
        int unmodeled_0c;
    } defocus[3]; /* +0xd0 */
    DoublewordAlignedVector4 saved_look_at;
    DoublewordAlignedVector4 saved_position;
};

/* Interpolation state of the camera pair (position, look-at): the per-frame
 * step, the frames still to run and the yaw being blended. */
typedef struct HokanState {
    float position_step;      /* +0x00 */
    float look_at_step;       /* +0x04 */
    float position_remaining; /* +0x08 */
    float look_at_remaining;  /* +0x0c */
    float previous_yaw;       /* +0x10 */
    float current_yaw;        /* +0x14 */
} HokanState;

/*
 * A mesh header of the map's collision file, as UnduDataGetHeader returns it
 * for a camera floor (the identical record of src/main/Undulate.h). Its table
 * references are byte offsets from the start of the file, which stays as it
 * was loaded: the accessors below add the file's address.
 */
typedef struct CameraFloorMesh {
    unsigned short triangle_count; /* +0x00 */
    unsigned short identifier;     /* +0x02 */
    unsigned int vertices;         /* +0x04 */
    unsigned int normals;          /* +0x08 */
    unsigned int triangles;        /* +0x0c */
    unsigned int attributes;       /* +0x10 */
} CameraFloorMesh;

/* A floor triangle: its corners are byte offsets into the vertex block, its
 * neighbours byte offsets into the triangle list (-1 for none). */
struct CameraFloorTriangle {
    unsigned char unmodeled_00[8];
    unsigned short corner[3]; /* +0x08 */
    unsigned char unmodeled_0e[2];
    short neighbor[3]; /* +0x10 */
    unsigned char unmodeled_16[2];
};

_Static_assert(sizeof(CameraFloorMesh) == 0x14, "collision mesh header layout");
_Static_assert(sizeof(struct CameraFloorTriangle) == 0x18, "collision triangle layout");

typedef struct CameraFloorVertex {
    float x;
    float y;
    float z;
} CameraFloorVertex;

extern const float x1_cameraYawHalfTurn;

extern const float x1_nearestCenterInitialDistance;
extern const float x1_oneThirdCornerSum;
extern const float x1_oneThirdCentroid;
extern const float x1_cameraLookAtMargin;
extern EnemyWorkEntry x1_enepc[16];

extern StudioCamera *x1_xglStudioGetActiveCamera(void);
extern float x1_xglRotTransPers(int *, void *, const float *, int);
/* The queries of src/main/Undulate.c. */
extern float x1_UnduCheck(float *sample, void *output, UnduParam *query);
extern void x1_UnduParamInit(UnduParam *query);
extern void x1_nmlModelSetGlobalFogCol(const Vector4 *color);
static void CameraType1(void);
static void CalcLookAt(struct CameraWork *work);
static void CalcCameraPos(struct CameraWork *work);
static void CameraType1Core(void);
static void CameraType0(void);
static void GameCameraMove(struct CameraWork *work);

static struct CameraWork cameraWork;

static float CfCameraOfsNow[4];

static HokanState HokanNow;

static UnduParam CamLookAt;

static DoublewordAlignedVector4 CamLookAtPos;

static UnduParam CamPos;

static DoublewordAlignedVector4 CamPosPos;

static unsigned char pre_mode;

static float pa_0;

static int t_1;

static UnduParam CamPlayer;

static Vector4 CamPlyPosOld;

/*
 * The camera advances on every piece of a frame (xgl_thread.h). MoveHokan moves by the length of
 * the piece (hokanDt) and counts its interpolation down only on the piece that starts a logic
 * frame (hokanTick). offsetMove is the offset smoothing that the piece starting a logic frame
 * chose for that whole logic frame: 0 none, 1 toward zero, 2 toward the facing offset.
 */
static float hokanDt = 1.0f;
static int hokanTick = 1;
static int offsetMove;

/*
 * The floor walkers of the look-at point and the camera position move from where they stood
 * toward their goals, sliding along the camera floor, so walking again toward the same goal can
 * end elsewhere. The walk of a logic frame therefore always starts from the walkers as the piece
 * that starts the logic frame left them before it moved (walkersHead), and the last piece of the
 * logic frame, which ends on the boundary, leaves the walkers where the original's single walk
 * would.
 */
typedef struct CameraWalkers {
    UnduParam look_at;
    DoublewordAlignedVector4 look_at_position;
    UnduParam position;
    DoublewordAlignedVector4 position_position;
} CameraWalkers;

static CameraWalkers walkersHead;
static uint64_t walkersHeadFrame = (uint64_t)-1; /* the logic frame they are of */

#define CAMERA_OFFSET_STILL 0
#define CAMERA_OFFSET_TO_ZERO 1
#define CAMERA_OFFSET_TO_FACING 2

/* The start of the current map's collision file, which the mesh references count from. */
static const unsigned char *cameraCollisionFile(void) {
    SubMapLoadState *map = x1_GameLoopState.map;

    return map != 0 ? map->id_file : 0;
}

/* The vertex block of a camera floor mesh. */
static const unsigned char *cameraMeshVertices(const LayoutHeader *header) {
    const CameraFloorMesh *mesh = (const CameraFloorMesh *)header;

    return cameraCollisionFile() + mesh->vertices;
}

/* The triangle list of a camera floor mesh. */
static const unsigned char *cameraMeshTriangles(const LayoutHeader *header) {
    const CameraFloorMesh *mesh = (const CameraFloorMesh *)header;

    return cameraCollisionFile() + mesh->triangles;
}

/* The triangle of a query's triangle reference (an offset from the start of the collision file). */
static const struct CameraFloorTriangle *cameraTriangleAt(int reference) {
    return (const struct CameraFloorTriangle *)(cameraCollisionFile() + reference);
}

/* Returns rise / run. When run is within 0.001 of zero, returns rise * 100 for
 * run >= 0 and rise * -100 for run <= 0 instead of dividing. */
static __inline__ float FloorSlope(float rise, float run) {
    if (run >= 0.0f && run < 0.001f) {
        return rise * 100.0f;
    }
    if (run <= 0.0f && -0.001f < run) {
        return rise * -100.0f;
    }
    return zgs_console_div(rise, run);
}

/*
 * Resets the game camera: default parameters for every CF camera definition,
 * a cleared interpolation state and offset, camera type 1 with the snap flag,
 * and camera id 0.
 */
void x1_GameCameraReset(void) {
    StudioCamera *camera;
    int i;

    camera = x1_xglStudioGetCamera2(0);
    camera->state = STUDIO_CAMERA_STATE_GAME;
    camera->rotation.vector.z = 0.0f;
    for (i = 0; i < CF_CAMERA_COUNT; i++) {
        x1_CfCameraDefine[i].pedestal_mode = 0;
        x1_CfCameraDefine[i].current_yaw = 0.0f;
        x1_CfCameraDefine[i].offset[0] = 0.0f;
        x1_CfCameraDefine[i].offset[1] = 0.0f;
        x1_CfCameraDefine[i].offset[2] = 0.0f;
        x1_CfCameraDefine[i].perspective = CAMERA_DEFAULT_PERSPECTIVE;
        x1_CfCameraDefine[i].parameters.offset.first_mode = CAMERA_DEFAULT_OFFSET_FIRST_FRAMES;
        x1_CfCameraDefine[i].parameters.offset.first_value = CAMERA_DEFAULT_OFFSET_RATE;
        x1_CfCameraDefine[i].parameters.offset.second_mode = CAMERA_DEFAULT_OFFSET_SECOND_FRAMES;
        x1_CfCameraDefine[i].parameters.offset.second_value = CAMERA_DEFAULT_OFFSET_RATE;
        x1_CfCameraDefine[i].angles.values[0] = CAMERA_DEFAULT_PITCH;
        x1_CfCameraDefine[i].angles.values[1] = 0.0f;
        x1_CfCameraDefine[i].angles.values[2] = 0.0f;
        x1_CfCameraDefine[i].angles.values[3] = CAMERA_DEFAULT_DISTANCE;
        x1_CfCameraDefine[i].lock_position[0] = 0.0f;
        x1_CfCameraDefine[i].lock_position[1] = 0.0f;
        x1_CfCameraDefine[i].lock_position[2] = 0.0f;
        x1_CfCameraDefine[i].lock_mode = 0;
        x1_CfCameraDefine[i].interpolation[0] = CAMERA_DEFAULT_INTERPOLATION;
        x1_CfCameraDefine[i].interpolation[1] = CAMERA_DEFAULT_INTERPOLATION;
        x1_CfCameraDefine[i].fog_parameters[0] = 0.0f;
        x1_CfCameraDefine[i].fog_parameters[1] = 0.0f;
        x1_CfCameraDefine[i].defocus[0].depth = 0.0f;
        x1_CfCameraDefine[i].defocus[1].depth = 0.0f;
        x1_CfCameraDefine[i].defocus[2].depth = 0.0f;
    }
    HokanNow.position_step = 0.0f;
    HokanNow.look_at_step = 0.0f;
    HokanNow.position_remaining = 0.0f;
    HokanNow.look_at_remaining = 0.0f;
    HokanNow.previous_yaw = 0.0f;
    HokanNow.current_yaw = 0.0f;
    CfCameraOfsNow[0] = 0.0f;
    CfCameraOfsNow[1] = 0.0f;
    CfCameraOfsNow[2] = 0.0f;
    x1_GameLoopState.camera_mode = GAME_CAMERA_MODE_TYPE1;
    x1_GameLoopState.camera_callback = x1_GameCamera;
    x1_GameLoopState.camera_flags |= GAME_CAMERA_FLAG_SNAP;
    x1_GameCameraChangeID(0, 0, 0);
}

/* Saves the studio camera, the camera 0 angles and the camera callback. */
void x1_GameCameraStateSave(void) {
    StudioCamera *camera;

    camera = x1_xglStudioGetCamera2(0);
    x1_save_cam = *camera;
    QuadwordCopy(x1_GameLoopState.saved_camera_angles, x1_CfCameraDefine[0].angles.values);
    x1_GameLoopState.saved_camera_callback = x1_GameLoopState.camera_callback;
}

/*
 * Restores the state saved by GameCameraStateSave, clears the interpolation
 * countdowns, and makes studio camera 0 the only active camera.
 */
void x1_GameCameraStateRestore(void) {
    StudioCamera *camera;
    StudioCamera *active;

    camera = x1_xglStudioGetCamera2(0);
    *camera = x1_save_cam;
    camera->state = STUDIO_CAMERA_STATE_GAME;
    camera->rotation.vector.z = 0.0f;
    QuadwordCopy(x1_CfCameraDefine[0].angles.values, x1_GameLoopState.saved_camera_angles);
    x1_GameLoopState.camera_callback = x1_GameLoopState.saved_camera_callback;
    HokanNow.position_step = 0.0f;
    HokanNow.look_at_step = 0.0f;
    HokanNow.position_remaining = 0.0f;
    HokanNow.look_at_remaining = 0.0f;
    do {
        active = x1_xglStudioGetActiveCamera();
        if (active != 0) {
            active->active = 0;
        }
    } while (active != 0);
    x1_xglStudioGetCamera2(0)->active = 1;
    x1_xglCameraSyncPictureWidth(camera);
}

/*
 * Switches the camera's floor header to the one for id. When that header
 * does not exist, the default camera id is used instead.
 */
void x1_GameCameraChangeID(int id, int unused1, int unused2) {
    LayoutHeader *header;

    if (x1_GameLoopState.camera_id != id) {
        header = x1_UnduDataGetHeader(UNDU_HEADER_CAMERA_FLOOR, id);
        if (header == 0) {
            id = GAME_CAMERA_ID_DEFAULT;
            header = x1_UnduDataGetHeader(UNDU_HEADER_CAMERA_FLOOR, GAME_CAMERA_ID_DEFAULT);
        }
        x1_GameLoopState.camera_flags |= GAME_CAMERA_FLAG_MODE_CHANGED;
        x1_GameLoopState.camera_id = id;
        CamLookAt.queryCursor = 0;
        CamLookAt.header = header;
        CamPos.queryCursor = 0;
        CamPos.header = header;
        CamLookAt.queryFlags = 0;
        CamPos.queryFlags = 0;
    }
}

/*
 * Moves current toward target by one step. Snaps to target when *remaining
 * is zero or the snap flag is set, or when *remaining (counted down by step)
 * runs out or the distance is outside [step, CAMERA_HOKAN_MAX_DISTANCE].
 * Otherwise current interpolates toward target. unused is not read.
 *
 * Each logic frame multiplies the distance to the target by *remaining. A piece of hokanDt logic
 * frames multiplies it by *remaining to the power hokanDt, so the pieces of a logic frame give
 * the factor of the logic frame. The countdown and its tests belong to the piece that starts the
 * logic frame.
 */
static void MoveHokan(void *unused, const Vector4 *target, Vector4 *current, float step, float *remaining) {
    Vector4 difference;
    float distance;

    (void)unused;
    if (*remaining == 0.0f || (MoveHokanStateFlag & GAME_CAMERA_FLAG_SNAP) != 0) {
        *remaining = 0.0f;
        QuadwordCopy(current, target);
        return;
    }

    difference = zgs_vec_sub(*current, *target);

    if (hokanTick) {
        distance =
            __builtin_sqrtf(difference.x * difference.x + difference.y * difference.y + difference.z * difference.z);

        *remaining -= step;
        if (distance < step || CAMERA_HOKAN_MAX_DISTANCE < distance || *remaining < 0.0f)
            *remaining = 0.0f;
    }

    if (*remaining == 0.0f) {
        QuadwordCopy(current, target);
    } else {
        x1_xglVectorScaleAddXYZ(zstep_decay(*remaining, hokanDt), current, &difference, target);
    }
}

/* Writes the point the camera looks at: the source position plus the camera offset, raised by the centre height. */
static void GetCenter(Vector4 *center, const Actor *source) {
    float vertical_offset;

    vertical_offset = CAMERA_CENTER_HEIGHT;
    if (source->inUseId >= CAMERA_LARGE_ACTOR_ID) {
        vertical_offset = CAMERA_CENTER_HEIGHT_LARGE;
    }

    /* The camera follows the actor where the picture shows it: on a piece of a logic frame the
     * logic already holds the position of the frame's end. */
    Vector4 shown;

    x1_ActStepShownPosition((Actor *)source, &shown);
    center->x = CfCameraOfsNow[0] + shown.x;
    center->y = CfCameraOfsNow[1] + shown.y + vertical_offset;
    center->z = CfCameraOfsNow[2] + shown.z;
    center->w = 1.0f;
}

/*
 * Writes to destination the camera position at distance angles[3] from
 * position, rotated by yaw angles[1] and pitch angles[0].
 */
static void GetCameraPos(float *destination, const float *position, const float *angles) {
    struct CameraWork *work = &cameraWork;

    work->translation[0] = 0.0f;
    work->translation[1] = 0.0f;
    work->translation[2] = angles[3];
    work->translation[3] = 1.0f;
    x1_xglMatrixStackUnit();
    x1_xglMatrixStackTrans(position);
    x1_xglMatrixStackRotY(angles[1]);
    x1_xglMatrixStackRotX(angles[0]);
    x1_xglMatrixStackTrans(work->translation);
    x1_xglMatrixStackSave(work->matrix);
    destination[0] = work->matrix[3][0];
    destination[1] = work->matrix[3][1];
    destination[2] = work->matrix[3][2];
}

/* Writes the centroid of the floor triangle whose centre is nearest point (in x and z). */
static void GetNearestCenter(Vector4 *center, const LayoutHeader *header, const Vector4 *point) {
    const struct CameraFloorTriangle *triangle;
    const struct CameraFloorTriangle *nearest;
    const unsigned char *vertices;
    const CameraFloorVertex *first;
    const CameraFloorVertex *second;
    const CameraFloorVertex *third;
    float best;
    float distance;
    unsigned int count;
    unsigned int remaining;

    count = ((const CameraFloorMesh *)header)->triangle_count;
    nearest = 0;
    best = x1_nearestCenterInitialDistance;
    triangle = (const struct CameraFloorTriangle *)cameraMeshTriangles(header);
    vertices = cameraMeshVertices(header);
    if (count != 0) {
        remaining = count;
        do {
            float dx;
            float dz;
            const CameraFloorVertex *corner_first;
            const CameraFloorVertex *corner_second;
            const CameraFloorVertex *corner_third;

            unsigned short first_offset = triangle->corner[0];
            unsigned short second_offset = triangle->corner[1];
            unsigned short third_offset = triangle->corner[2];

            corner_first = (const CameraFloorVertex *)(vertices + first_offset);
            corner_second = (const CameraFloorVertex *)(vertices + second_offset);
            corner_third = (const CameraFloorVertex *)(vertices + third_offset);
            dx = (corner_first->x + corner_second->x + corner_third->x) * x1_oneThirdCornerSum - point->x;
            dz = (corner_first->z + corner_second->z + corner_third->z) * x1_oneThirdCornerSum - point->z;
            distance = dx * dx + dz * dz;
            if (distance < best) {
                best = distance;
                nearest = triangle;
            }
            triangle++;
        } while (--remaining != 0);
    }
    /* The original read the triangle at address 0 for a mesh without triangles. The point is kept instead. */
    if (nearest == 0) {
        center->x = point->x;
        center->y = point->y;
        center->z = point->z;
        return;
    }
    first = (const CameraFloorVertex *)(vertices + nearest->corner[0]);
    second = (const CameraFloorVertex *)(vertices + nearest->corner[1]);
    third = (const CameraFloorVertex *)(vertices + nearest->corner[2]);
    center->x = (first->x + second->x + third->x) * x1_oneThirdCentroid;
    center->y = (first->y + second->y + third->y) * x1_oneThirdCentroid;
    center->z = (first->z + second->z + third->z) * x1_oneThirdCentroid;
}

/*
 * Probes the ground under the look-at point (CamLookAtPos). When no floor is
 * found, the probe moves to the nearest floor triangle's centroid and is then
 * swept toward the look-at point.
 */
static void CalcLookAt(struct CameraWork *work) {
    float requestedLookAtHeight;
    float lookAtDeltaX;
    float lookAtDeltaZ;
    float maximumLookAtHeight;
    float distance;
    int steps;

    work->look_at_delta = zgs_vec_sub(work->look_at, CamLookAtPos);
    CamLookAt.attrMask = 3;
    x1_UnduCheck(&CamLookAtPos.x, &work->look_at_delta, &CamLookAt);
    if (CamLookAt.resultFlags & 3) {
        requestedLookAtHeight = work->look_at.y;
        CamLookAt.attrMask = 2;
        CamLookAtPos.y = requestedLookAtHeight;
        work->look_at_delta = zgs_vec_sub(work->look_at, CamLookAtPos);
        x1_UnduCheck(&CamLookAtPos.x, &work->look_at_delta, &CamLookAt);
    }
    if (CamLookAt.height == GROUND_HEIGHT_NONE) {
        GetNearestCenter(&CamLookAtPos, CamLookAt.header, &work->look_at);
        CamLookAt.queryCursor = 0;
        CamLookAt.queryFlags = 0;
        x1_UnduCheck(&CamLookAtPos.x, 0, &CamLookAt);
        work->look_at_delta = zgs_vec_sub(work->look_at, CamLookAtPos);
        CamLookAt.attrMask = 3;
        x1_UnduCheck(&CamLookAtPos.x, &work->look_at_delta, &CamLookAt);
        if ((x1_GameLoopState.camera_mode == GAME_CAMERA_MODE_FLOOR_FOLLOW) || (CamLookAt.height < CamLookAtPos.y)) {
            CamLookAtPos.y = CamLookAt.height;
        }
        maximumLookAtHeight = work->look_at.y;
        if (maximumLookAtHeight < CamLookAtPos.y) {
            CamLookAtPos.y = maximumLookAtHeight;
        }
        CamLookAt.attrMask = 2;
        work->look_at_delta = zgs_vec_sub(work->look_at, CamLookAtPos);
        lookAtDeltaX = work->look_at_delta.x;
        lookAtDeltaZ = work->look_at_delta.z;
        distance = (lookAtDeltaX * lookAtDeltaX) + (lookAtDeltaZ * lookAtDeltaZ);
        distance = 2.0f * ZGS_DOUBLE_TO_FLOAT(sqrt(distance));
        if (distance > 10.0f) {
            distance = 10.0f;
        }
        if (distance < 1.0f) {
            distance = 1.0f;
        }
        steps = (int)distance;
        work->translation[0] = work->look_at_delta.x / distance;
        work->translation[2] = work->look_at_delta.z / distance;
        work->translation[1] = work->look_at_delta.y / distance;
        for (; steps >= 0; steps--) {
            x1_UnduCheck(&CamLookAtPos.x, work->translation, &CamLookAt);
        }
    }
}

/*
 * Probes the ground under the camera position and sets the position height to
 * the floor when the floor is below it (always in floor-follow mode). When no
 * floor is found, the probe starts from the look-at point instead.
 */
static void CalcCameraPos(struct CameraWork *work) {
    float height;

    work->probe_delta = zgs_vec_sub(work->position, CamPosPos);
    x1_UnduCheck(&CamPosPos.x, &work->probe_delta, &CamPos);
    height = CamPos.height;
    if (height != GROUND_HEIGHT_NONE && (CamPos.resultFlags & 3) == 0) {
        if (x1_GameLoopState.camera_mode == GAME_CAMERA_MODE_FLOOR_FOLLOW) {
            CamPosPos.y = height;
        } else if (height < CamPosPos.y) {
            CamPosPos.y = height;
        }
    } else {
        QuadwordCopy(&CamPosPos, &CamLookAtPos);
        CamPos.queryCursor = 0;
        CamPos.queryFlags = 0;
        x1_UnduCheck(&CamPosPos.x, 0, &CamPos);
        work->position_delta = zgs_vec_sub(work->position, CamPosPos);
        if (-0.001f < work->position_delta.x && work->position_delta.x < 0.001f) {
            work->position_delta.x = work->position_delta.x * 100.0f;
        }
        if (work->position_delta.z > -0.001f && work->position_delta.z < 0.001f) {
            work->position_delta.z = work->position_delta.z * 100.0f;
        }
        CamPos.attrMask = 3;
        x1_UnduCheck(&CamPosPos.x, &work->position_delta, &CamPos);
        CamPos.attrMask = 2;
        if (x1_GameLoopState.camera_mode != GAME_CAMERA_MODE_FLOOR_FOLLOW) {
            if (!(CamPos.height < CamPosPos.y)) {
                return;
            }
        }
        CamPosPos.y = CamPos.height;
    }
}

/*
 * Camera mode 0: places the view at the look-at point. The floor under the
 * goal is used when present; otherwise the camera walks the floor triangles
 * along the line of sight and pulls in to the floor edge it crosses.
 */
static void CameraType0(void) {
    struct CameraWork *work = &cameraWork;
    UnduParam ground;
    UnduParam edge_probe;
    Vector4 hit;
    const struct CameraFloorTriangle *triangle;
    const unsigned char *vertices;
    const unsigned char *triangles;
    const CameraFloorVertex *corner0;
    const CameraFloorVertex *corner1;
    const CameraFloorVertex *corner2;
    const CameraFloorVertex *edge_start;
    const CameraFloorVertex *edge_end;
    float floor_height;
    Vector4 *look_at_out;
    float eye_side, goal_side, start_side, end_side;
    float eye_x, eye_z, goal_x, goal_z;
    float run_z, run_x, ray_length, reach;
    float eye_slope, edge_slope;
    float hit_x, hit_z, along;
    float start_x, start_z;
    int crossed_edge;
    int step;

    if (work->definition->angles.values[3] < CAMERA_MIN_DISTANCE) {
        work->definition->angles.values[3] = CAMERA_MIN_DISTANCE;
    }
    GetCenter(&work->look_at, work->target);
    look_at_out = &work->view->look_at;
    MoveHokan(work, &work->look_at, look_at_out, HokanNow.look_at_step, &HokanNow.look_at_remaining);
    GetCameraPos(&work->look_at_delta.x, &work->view->look_at.x, work->definition->angles.values);
    /* Probe the floor under the look-at goal. */
    x1_UnduParamInit(&ground);
    ground.header = x1_UnduDataGetHeader(UNDU_HEADER_CAMERA_FLOOR, x1_GameLoopState.camera_id);
    ground.limit = UNDU_PROBE_LIMIT;
    floor_height = x1_UnduCheck(&work->look_at_delta.x, 0, &ground);
    if (floor_height != GROUND_HEIGHT_NONE) {
        CamPosPos.x = work->look_at_delta.x;
        CamPosPos.z = work->look_at_delta.z;
        if (work->look_at_delta.y < floor_height) {
            CamPosPos.y = work->look_at_delta.y;
        } else {
            CamPosPos.y = floor_height;
        }
    } else {
        x1_UnduParamInit(&edge_probe);
        edge_probe.header = x1_UnduDataGetHeader(UNDU_HEADER_CAMERA_FLOOR, x1_GameLoopState.camera_id);
        edge_probe.limit = UNDU_PROBE_LIMIT;
        x1_UnduCheck(&work->look_at.x, 0, &edge_probe);
        /* No floor under the goal: walk the floor triangles along the line of sight. */
        if (edge_probe.queryCursor != 0) {
            triangle = cameraTriangleAt(edge_probe.queryCursor);
            goal_x = work->look_at_delta.x;
            crossed_edge = 0;
            goal_z = work->look_at_delta.z;
            step = 0;
            triangles = cameraMeshTriangles(edge_probe.header);
            vertices = cameraMeshVertices(edge_probe.header);
            do {
                corner0 = (const CameraFloorVertex *)(vertices + triangle->corner[0]);
                corner1 = (const CameraFloorVertex *)(vertices + triangle->corner[1]);
                corner2 = (const CameraFloorVertex *)(vertices + triangle->corner[2]);
                eye_side = FLOOR_DETERMINANT(work->look_at.x, work->look_at.z, corner0->x, corner0->z,
                                             corner1->x, corner1->z);
                goal_side = FLOOR_DETERMINANT(work->look_at_delta.x, work->look_at_delta.z, corner0->x,
                                              corner0->z, corner1->x, corner1->z);
                if (eye_side <= 0.0f && goal_side >= 0.0f && (eye_side != 0.0f || goal_side != 0.0f)) {
                    start_side = FLOOR_DETERMINANT(corner0->x, corner0->z, work->look_at.x, work->look_at.z,
                                                   work->look_at_delta.x, work->look_at_delta.z);
                    end_side = FLOOR_DETERMINANT(corner1->x, corner1->z, work->look_at.x, work->look_at.z,
                                                 work->look_at_delta.x, work->look_at_delta.z);
                    if ((start_side <= 0.0f && end_side >= 0.0f) || (start_side >= 0.0f && end_side <= 0.0f)) {
                        if (triangle->neighbor[0] == -1) {
                            crossed_edge = 1;
                            break;
                        }
                        triangle = (const struct CameraFloorTriangle *)(triangles + triangle->neighbor[0]);
                        continue;
                    }
                }
                eye_side = FLOOR_DETERMINANT(work->look_at.x, work->look_at.z, corner1->x, corner1->z,
                                             corner2->x, corner2->z);
                goal_side = FLOOR_DETERMINANT(work->look_at_delta.x, work->look_at_delta.z, corner1->x,
                                              corner1->z, corner2->x, corner2->z);
                if (eye_side <= 0.0f && goal_side >= 0.0f && (eye_side != 0.0f || goal_side != 0.0f)) {
                    start_side = FLOOR_DETERMINANT(corner1->x, corner1->z, work->look_at.x, work->look_at.z,
                                                   work->look_at_delta.x, work->look_at_delta.z);
                    end_side = FLOOR_DETERMINANT(corner2->x, corner2->z, work->look_at.x, work->look_at.z,
                                                 work->look_at_delta.x, work->look_at_delta.z);
                    if ((start_side <= 0.0f && end_side >= 0.0f) || (start_side >= 0.0f && end_side <= 0.0f)) {
                        if (triangle->neighbor[1] == -1) {
                            crossed_edge = 2;
                            break;
                        }
                        triangle = (const struct CameraFloorTriangle *)(triangles + triangle->neighbor[1]);
                        continue;
                    }
                }
                eye_side = FLOOR_DETERMINANT(work->look_at.x, work->look_at.z, corner2->x, corner2->z,
                                             corner0->x, corner0->z);
                goal_side = FLOOR_DETERMINANT(work->look_at_delta.x, work->look_at_delta.z, corner2->x,
                                              corner2->z, corner0->x, corner0->z);
                if (eye_side <= 0.0f && goal_side >= 0.0f && (eye_side != 0.0f || goal_side != 0.0f)) {
                    start_side = FLOOR_DETERMINANT(corner2->x, corner2->z, work->look_at.x, work->look_at.z,
                                                   work->look_at_delta.x, work->look_at_delta.z);
                    end_side = FLOOR_DETERMINANT(corner0->x, corner0->z, work->look_at.x, work->look_at.z,
                                                 work->look_at_delta.x, work->look_at_delta.z);
                    if ((start_side <= 0.0f && end_side >= 0.0f) || (start_side >= 0.0f && end_side <= 0.0f)) {
                        if (triangle->neighbor[2] == -1) {
                            crossed_edge = 3;
                            break;
                        }
                        triangle = (const struct CameraFloorTriangle *)(triangles + triangle->neighbor[2]);
                        continue;
                    }
                }
                break;
            } while (++step < CAMERA_EDGE_WALK_MAX);
            if (crossed_edge > 0) {
                edge_start = 0;
                edge_end = 0;
                switch (crossed_edge) {
                case 1:
                    edge_start = (const CameraFloorVertex *)(vertices + triangle->corner[0]);
                    edge_end = (const CameraFloorVertex *)(vertices + triangle->corner[1]);
                    break;
                case 2:
                    edge_start = (const CameraFloorVertex *)(vertices + triangle->corner[1]);
                    edge_end = (const CameraFloorVertex *)(vertices + triangle->corner[2]);
                    break;
                case 3:
                    edge_start = (const CameraFloorVertex *)(vertices + triangle->corner[2]);
                    edge_end = (const CameraFloorVertex *)(vertices + triangle->corner[0]);
                    break;
                }
                start_x = edge_start->x;
                start_z = edge_start->z;
                eye_slope = FloorSlope(goal_z - work->look_at.z, goal_x - work->look_at.x);
                edge_slope = FloorSlope(edge_end->z - start_z, edge_end->x - start_x);
                /* The console's float unit gives the largest float for a division by 0 and
                 * clamps an overflowing product, where IEEE gives infinity and NaN: an edge
                 * along z with the eye ray nearly along z gives both lines the same clamped
                 * slope, and a camera straight above the look-at point a run of 0. */
                hit_x = zgs_console_div((edge_slope * start_x - start_z) - eye_slope * work->look_at.x + work->look_at.z,
                                       edge_slope - eye_slope);
                hit_z = zgs_console_mul(eye_slope, hit_x - work->look_at.x) + work->look_at.z;
                hit.x = hit_x;
                hit.z = hit_z;
                hit.y = edge_start->y + (edge_end->y - edge_start->y) *
                                            zgs_console_div(hit_x - edge_start->x, edge_end->x - edge_start->x);
                run_x = hit_x - work->look_at.x;
                run_z = hit_z - work->look_at.z;
                ray_length = __builtin_sqrtf(run_x * run_x + run_z * run_z);
                run_x = work->look_at_delta.x - work->look_at.x;
                run_z = work->look_at_delta.z - work->look_at.z;
                reach = ray_length - 0.1f;
                along = zgs_console_div(reach, __builtin_sqrtf(run_x * run_x + run_z * run_z));
                CamPosPos.x = work->look_at.x + zgs_console_mul(run_x, along);
                hit.x = CamPosPos.x;
                CamPosPos.y = work->look_at.y + zgs_console_mul(work->look_at_delta.y - work->look_at.y, along);
                hit.y = CamPosPos.y;
                CamPosPos.z = work->look_at.z + zgs_console_mul(run_z, along);
                hit.z = CamPosPos.z;
            }
        } else if (x1_GameLoopState.camera_flags & GAME_CAMERA_FLAG_SNAP) {
            CamPosPos.x = work->look_at_delta.x;
            CamPosPos.y = work->look_at_delta.y;
            CamPosPos.z = work->look_at_delta.z;
        }
    }
    MoveHokan(work, &CamPosPos, &work->view->position, HokanNow.position_step,
              &HokanNow.position_remaining);
    work->look_at_delta = zgs_vec_sub_xyz(work->view->look_at, work->view->position);
    work->view->rotation.y = x1_xglAtan2(work->look_at_delta.x, work->look_at_delta.z) + 3.1415927f;
    work->view->rotation.x = x1_xglAtan2(work->look_at_delta.y,
                                            __builtin_sqrtf(work->look_at_delta.x * work->look_at_delta.x +
                                                            work->look_at_delta.z * work->look_at_delta.z));
    QuadwordCopy(&work->view->focus, &work->look_at);
}

/*
 * Computes the look-at point and the camera position for camera type 1,
 * applying the lock-position overrides, and moves both toward their targets.
 */
static void CameraType1Core(void) {
    struct CameraWork *work = &cameraWork;

    GetCenter(&work->look_at, work->target);
    if (work->definition->lock_mode != 0) {
        if (work->definition->lock_mode & 1) {
            work->look_at.x = work->definition->lock_position[0];
        }
        if (work->definition->lock_mode & 2) {
            work->look_at.y = work->definition->lock_position[1];
        }
        if (work->definition->lock_mode & 4) {
            work->look_at.z = work->definition->lock_position[2];
        }
    }
    CalcLookAt(work);
    GetCameraPos(&work->position.x, &CamLookAtPos.x, work->definition->angles.values);
    if (work->definition->lock_mode != 0) {
        if (work->definition->lock_mode & 1) {
            work->position.x = work->definition->lock_position[0];
        }
        if (work->definition->lock_mode & 2) {
            work->position.y = work->definition->lock_position[1];
        }
        if (work->definition->lock_mode & 4) {
            work->position.z = work->definition->lock_position[2];
        }
    }
    CalcCameraPos(work);
    MoveHokan(work, &CamLookAtPos, &work->view->look_at, HokanNow.look_at_step,
              &HokanNow.look_at_remaining);
    MoveHokan(work, &CamPosPos, &work->view->position, HokanNow.position_step,
              &HokanNow.position_remaining);
    if (work->view->position.z - x1_cameraLookAtMargin < work->view->look_at.z) {
        work->view->look_at.z = work->view->position.z - x1_cameraLookAtMargin;
    }
}

/*
 * Camera mode 1: runs CameraType1Core and sets the view rotation from the
 * look direction. The yaw is taken from the blended previous or current yaw
 * (HokanNow) when the direct value would cross the half-turn.
 */
static void CameraType1(void) {
    struct CameraWork *work = &cameraWork;
    float previous_delta;
    float current_delta;
    float yaw_delta;
    float product;
    float yaw_period;

    if (work->definition->angles.values[3] < CAMERA_MIN_DISTANCE) {
        work->definition->angles.values[3] = CAMERA_MIN_DISTANCE;
    }
    work->view->perspective = work->definition->perspective;

    CameraType1Core();

    {
        float *look_at_delta = &work->look_at_delta.x;
        struct CameraView *view = work->view;
        const Vector4 *view_look_at = &view->look_at;
        const Vector4 *view_position = &view->position;

        zgs_vec_store(look_at_delta, zgs_vec_sub_xyz(zgs_vec_load(view_look_at), zgs_vec_load(view_position)));
    }

    work->view->rotation.y = x1_xglAtan2(work->look_at_delta.x, work->look_at_delta.z) + 3.1415927f;
    work->view->rotation.x = x1_xglAtan2(
        work->look_at_delta.y, __builtin_sqrtf((work->look_at_delta.x * work->look_at_delta.x) +
                                                     (work->look_at_delta.z * work->look_at_delta.z)));

    previous_delta = HokanNow.previous_yaw - work->view->rotation.y;
    current_delta = HokanNow.current_yaw - work->view->rotation.y;
    yaw_delta = HokanNow.previous_yaw - HokanNow.current_yaw;
    yaw_period = 6.2831855f;
    if (previous_delta < -3.1415927f) {
        previous_delta += yaw_period;
    }
    if (current_delta < -3.1415927f) {
        current_delta += yaw_period;
    }
    if (3.1415927f < previous_delta) {
        previous_delta -= yaw_period;
    }
    if (3.1415927f < current_delta) {
        current_delta -= yaw_period;
    }
    if (yaw_delta < 0.0f) {
        yaw_delta += yaw_period;
        while (yaw_delta < 0.0f) {
            yaw_delta += yaw_period;
        }
    }
    if (3.1415927f < yaw_delta) {
        yaw_delta = yaw_period - yaw_delta;
    }

    product = previous_delta * current_delta;
    if (previous_delta < 0.0f) {
        previous_delta = -previous_delta;
    }
    if (current_delta < 0.0f) {
        current_delta = -current_delta;
    }
    if (product > 0.0f || yaw_delta < previous_delta || yaw_delta < current_delta) {
        if (previous_delta < current_delta) {
            work->view->rotation.y = HokanNow.previous_yaw;
        } else {
            work->view->rotation.y = HokanNow.current_yaw;
        }
    }

    QuadwordCopy(&work->view->focus, &work->look_at);
}

/*
 * Camera mode 4 (pedestal): places the view at the definition's offset.
 * pedestal[3] selects a fixed look-at, the target as look-at, or a fixed
 * rotation.
 */
static void CameraType4(void) {
    struct CameraWork *work = &cameraWork;
    const CfCameraDefinition *definition;
    int mode;
    float horizontal;

    definition = work->definition;
    CamPosPos.x = definition->offset[0];
    CamPosPos.y = definition->offset[1];
    CamPosPos.z = definition->offset[2];
    work->view->perspective = definition->perspective;
    mode = x1_F2I(definition->parameters.pedestal[3]);
    switch (mode) {
    case CAMERA_PEDESTAL_LOOK_AT_FIXED:
        work->look_at.x = definition->parameters.pedestal[0];
        work->look_at.y = definition->parameters.pedestal[1];
        work->look_at.z = definition->parameters.pedestal[2];
        break;
    case CAMERA_PEDESTAL_LOOK_AT_TARGET: GetCenter(&work->look_at, work->target); break;
    case CAMERA_PEDESTAL_ROTATION_FIXED:
        work->view->rotation.x = definition->parameters.pedestal[0];
        work->view->rotation.y = definition->parameters.pedestal[1];
        work->view->rotation.z = definition->parameters.pedestal[2];
        break;
    }
    MoveHokan(work, &CamPosPos, &work->view->position, HokanNow.position_step,
              &HokanNow.position_remaining);
    if (mode >= CAMERA_PEDESTAL_LOOK_AT_FIXED) {
        if (mode < CAMERA_PEDESTAL_ROTATION_FIXED) {
            MoveHokan(work, &work->look_at, &work->view->look_at, HokanNow.look_at_step,
                      &HokanNow.look_at_remaining);
            work->look_at_delta = zgs_vec_sub_xyz(work->view->look_at, work->view->position);
            work->view->rotation.y =
                x1_xglAtan2(work->look_at_delta.x, work->look_at_delta.z) + x1_cameraYawHalfTurn;
            horizontal = __builtin_sqrtf(work->look_at_delta.x * work->look_at_delta.x +
                                         work->look_at_delta.z * work->look_at_delta.z);
            work->view->rotation.x = x1_xglAtan2(work->look_at_delta.y, horizontal);
            QuadwordCopy(&work->view->focus, &work->look_at);
        }
    }
}

/*
 * Fills the defocus layers (GameDefocusParam 4 to 7) from the definition's
 * three defocus entries, with depths projected from the look-at point.
 */
static void GameCameraDefocus(struct CameraWork *work) {
    StudioCamera *camera;
    DefocusLayer *layers = x1_GameDefocusParam;
    float scale;

    camera = x1_xglStudioGetCamera2(0);
    work->translation[0] = CamLookAtPos.x;
    work->translation[1] = CamLookAtPos.y;
    work->translation[2] = CamLookAtPos.z;
    work->translation[3] = 1.0f;
    scale = x1_xglRotTransPers(work->screen, 0, work->translation, 0) * camera->screenScale.z;
    work->defocus[0].depth = work->screen[2] + x1_F2I(work->definition->defocus[0].depth * scale);
    work->defocus[1].depth = work->screen[2] + x1_F2I(work->definition->defocus[1].depth * scale);
    work->defocus[2].depth = work->screen[2] + x1_F2I(work->definition->defocus[2].depth * scale);
    layers[4].type = 0;
    layers[5].type = 0;
    layers[6].type = 0;
    layers[7].type = 0;
    if (work->definition->defocus[0].depth != 0.0f) {
        layers[4].parameters[0] = 0;
        layers[4].type = 2;
        layers[4].parameters[1] = work->defocus[0].depth;
        layers[5].type = 3;
        layers[5].parameters[0] = 1;
        layers[5].parameters[1] = CAMERA_DEFOCUS_COLOR;
        layers[5].parameters[2] = work->definition->defocus[0].width;
        layers[5].parameters[3] = work->definition->defocus[0].height;
        layers[5].parameters[4] = 0;
        layers[5].parameters[5] = 0;
    }
    if (work->definition->defocus[1].depth != 0.0f) {
        layers[6].type = 1;
        layers[6].parameters[1] = 1;
        layers[6].parameters[0] = 0;
        layers[6].parameters[2] = work->defocus[1].depth;
        layers[6].parameters[3] = CAMERA_DEFOCUS_COLOR;
        layers[6].parameters[4] = work->definition->defocus[1].width;
        layers[6].parameters[5] = work->definition->defocus[1].height;
        layers[6].parameters[6] = 0;
        layers[6].parameters[7] = 0;
    }
    if (work->definition->defocus[2].depth != 0.0f) {
        layers[7].type = 1;
        layers[7].parameters[1] = 1;
        layers[7].parameters[0] = 0;
        layers[7].parameters[2] = work->defocus[2].depth;
        layers[7].parameters[3] = CAMERA_DEFOCUS_COLOR;
        layers[7].parameters[4] = work->definition->defocus[2].width;
        layers[7].parameters[5] = work->definition->defocus[2].height;
        layers[7].parameters[6] = 0;
        layers[7].parameters[7] = 0;
    }
    x1_GameDefocusCheck();
}

/* Keeps the walkers as the piece that starts a logic frame leaves them before it moves. */
static void CameraWalkersSave(void) {
    walkersHead.look_at = CamLookAt;
    walkersHead.look_at_position = CamLookAtPos;
    walkersHead.position = CamPos;
    walkersHead.position_position = CamPosPos;
    walkersHeadFrame = x1_xglStepLogicFrame();
}

/* Puts the walkers back where the piece that started the logic frame left them before it moved. */
static void CameraWalkersLoad(void) {
    CamLookAt = walkersHead.look_at;
    CamLookAtPos = walkersHead.look_at_position;
    CamPos = walkersHead.position;
    CamPosPos = walkersHead.position_position;
}

/*
 * The part of the camera update that runs on every piece: the offset smoothing chosen on the
 * piece that started the logic frame, the view routine of the mode, the defocus layers and fog.
 */
static void GameCameraMove(struct CameraWork *work) {
    const float *fog;

    if (work->definition->pedestal_mode == 0) {
        if (offsetMove == CAMERA_OFFSET_TO_ZERO) {
            work->translation[0] = -CfCameraOfsNow[0];
            work->translation[1] = -CfCameraOfsNow[1];
            work->translation[2] = -CfCameraOfsNow[2];
            x1_xglVectorScaleAddXYZ(zstep_blend(work->definition->parameters.offset.second_value, hokanDt),
                                    (Vector4 *)CfCameraOfsNow, &work->translation_vector, (Vector4 *)CfCameraOfsNow);
        } else if (offsetMove == CAMERA_OFFSET_TO_FACING) {
            work->translation[0] = work->definition->offset[0];
            work->translation[1] = work->definition->offset[1];
            work->translation[2] = work->definition->offset[2];
            work->translation[3] = 1.0f;
            x1_xglMatrixStackUnit();
            x1_xglMatrixStackRotY(work->target->target_angle);
            x1_xglMatrixStackTrans(work->translation);
            x1_xglMatrixStackSave(work->matrix);
            zgs_vec_store(work->translation, zgs_vec_sub_xyz(zgs_vec_load(work->matrix[3]), zgs_vec_load(CfCameraOfsNow)));
            x1_xglVectorScaleAddXYZ(zstep_blend(work->definition->parameters.offset.first_value, hokanDt),
                                    (Vector4 *)CfCameraOfsNow, &work->translation_vector, (Vector4 *)CfCameraOfsNow);
        }
    } else {
        CfCameraOfsNow[0] = 0.0f;
        CfCameraOfsNow[1] = 0.0f;
        CfCameraOfsNow[2] = 0.0f;
    }
    /* Modes 0 and 2 use CameraType0, 1 and 3 CameraType1, 4 CameraType4. */
    switch (x1_GameLoopState.camera_mode) {
    default:
    case 0:
    case 2: CameraType0(); break;
    case 1:
    case 3: CameraType1(); break;
    case 4: CameraType4(); break;
    }
    GameCameraDefocus(work);
    fog = work->definition->fog_parameters;
    if (fog[0] != 0.0f && fog[1] != 0.0f) {
        x1_nmlModelSetGlobalFogDist(fog[0], fog[1], fog[2], fog[3]);
        x1_nmlModelSetGlobalFogCol(&work->definition->fog_color);
    }
}

/*
 * Per-frame game camera update. Picks the camera definition from the ground
 * under the player, applies the offset, runs the view routine for the current
 * mode, then sets the defocus layers and fog. Does nothing without a map.
 *
 * It runs on every piece of a frame. The choice of the definition and mode, the restart of the
 * interpolation, the snap and the frame counts of the offset belong to the piece that starts a
 * logic frame. The offset and the view move on every piece by its length.
 */
void x1_GameCamera(void) {
    struct CameraWork *work = &cameraWork;
    const CfCameraDefinition *previous;
    unsigned char mode;
    int index;
    float distance;
    int count;
    DoublewordAlignedVector4 *saved_look_at;
    DoublewordAlignedVector4 *saved_position;
    const int tick = x1_Step.tick;

    if (x1_GameLoopState.map == 0) {
        return;
    }
    hokanDt = x1_Step.dt;
    hokanTick = tick;
    work->initial_wait = CAMERA_INITIAL_WAIT;
    work->reserved_1f = 0;
    work->studio = x1_xglStudioGetCamera2(0);
    work->view = (struct CameraView *)((char *)work->studio + CAMERA_VIEW_OFFSET);
    work->look_at.w = 1.0f;
    work->target = x1_GameLoopState.controlled_actor;
    if (!tick) {
        work->definition = &x1_CfCameraDefine[x1_GameLoopState.camera_index];
        if ((x1_GameLoopState.camera_flags & GAME_CAMERA_FLAG_DISABLED) ||
            x1_GameLoopState.camera_mode == GAME_CAMERA_MODE_OFF ||
            walkersHeadFrame != x1_xglStepLogicFrame()) {
            return;
        }
        CameraWalkersLoad();
        GameCameraMove(work);
        return;
    }
    if (x1_GameLoopState.flags & GAME_FLAG_RESCAN_GROUND) {
        LayoutHeader *header;

        x1_GameLoopState.camera_id = GAME_CAMERA_ID_DEFAULT;
        x1_GameLoopState.camera_flags |=
            GAME_CAMERA_FLAG_SNAP | GAME_CAMERA_FLAG_MODE_CHANGED | GAME_CAMERA_FLAG_TRACK_PLAYER;
        x1_GameLoopState.camera_index = 0;
        x1_UnduParamInit(&CamPlayer);
        CamPlayer.header = x1_UnduDataGetHeader(UNDU_HEADER_CAMERA_GROUND, GAME_CAMERA_ID_DEFAULT);
        CamPlayer.attrMask = 0x810;
        header = x1_UnduDataGetHeader(UNDU_HEADER_CAMERA_FLOOR, GAME_CAMERA_ID_DEFAULT);
        x1_UnduParamInit(&CamLookAt);
        CamLookAt.header = header;
        CamLookAt.limit = UNDU_PROBE_LIMIT;
        CamLookAt.attrMask = 2;
        x1_UnduParamInit(&CamPos);
        CamPos.header = header;
        CamPos.limit = UNDU_PROBE_LIMIT;
        CamPos.attrMask = 2;
    }
    if (x1_GameLoopState.camera_flags & GAME_CAMERA_FLAG_TRACK_PLAYER) {
        QuadwordCopy(&CamPlyPosOld, &work->target->position);
    }
    if ((unsigned)(x1_enepc[work->target->number].encount_lock - CAMERA_ENEMY_STATE_FIRST) >=
        CAMERA_ENEMY_STATE_COUNT) {
        work->previous_mode = x1_GameLoopState.camera_mode;
        work->previous_index = x1_GameLoopState.camera_index;
        if ((x1_GameLoopState.camera_flags & GAME_CAMERA_FLAG_DISABLED) ||
            x1_GameLoopState.camera_mode == GAME_CAMERA_MODE_OFF) {
            x1_GameLoopState.camera_index = 0;
            x1_GameLoopState.camera_id = GAME_CAMERA_ID_DEFAULT;
        } else {
            if (CamPlayer.header != 0 && !(x1_GameLoopState.camera_flags & GAME_CAMERA_FLAG_NO_GROUND_PROBE)) {
                work->look_at_delta = zgs_vec_sub(work->target->position, CamPlyPosOld);
                x1_UnduCheck(&CamPlyPosOld.x, &work->look_at_delta, &CamPlayer);
                if (CamPlayer.height == GROUND_HEIGHT_NONE) {
                    QuadwordCopy(&CamPlyPosOld, &work->target->position);
                    CamPlayer.queryCursor = 0;
                    CamPlayer.queryFlags = 0;
                    x1_UnduCheck(&CamPlyPosOld.x, 0, &CamPlayer);
                }
                if ((CamPlayer.attribute & UNDU_ATTR_CAMERA_MASK) == UNDU_ATTR_CAMERA_SELECT) {
                    index = ((CamPlayer.attribute >> UNDU_ATTR_CAMERA_SHIFT) & UNDU_ATTR_CAMERA_INDEX_MASK) + 1;
                } else {
                    index = x1_GameLoopState.camera_index;
                }
                mode = x1_CfCameraDefine[index].pedestal_mode == 0 ? GAME_CAMERA_MODE_FLOOR_FOLLOW
                                                                : GAME_CAMERA_MODE_PEDESTAL;
            } else {
                index = 0;
                mode = GAME_CAMERA_MODE_TYPE0;
            }
            if (x1_GameLoopState.camera_mode != mode) {
                x1_GameLoopState.camera_mode = mode;
                x1_GameLoopState.camera_flags |= GAME_CAMERA_FLAG_MODE_CHANGED;
            }
            if (x1_GameLoopState.camera_index != index) {
                x1_GameLoopState.camera_index = index;
                x1_GameCameraChangeID(index, 0, 0);
            }
        }
    }
    work->definition = &x1_CfCameraDefine[x1_GameLoopState.camera_index];
    if (HokanNow.position_remaining == 0.0f) {
        HokanNow.position_step = work->definition->interpolation[0];
    }
    if (HokanNow.look_at_remaining == 0.0f) {
        HokanNow.look_at_step = work->definition->interpolation[1];
    }
    /* A mode change restarts the interpolation. */
    if (x1_GameLoopState.camera_flags & GAME_CAMERA_FLAG_MODE_CHANGED) {
        previous = &x1_CfCameraDefine[work->previous_index];
        if ((work->previous_mode == GAME_CAMERA_MODE_PEDESTAL && (previous->pedestal_interpolation & 1)) ||
            (x1_GameLoopState.camera_mode == GAME_CAMERA_MODE_PEDESTAL &&
             (work->definition->pedestal_interpolation & 1))) {
            float yaw;

            HokanNow.position_remaining = 0.0f;
            HokanNow.look_at_remaining = 0.0f;
            yaw = work->definition->current_yaw;
            HokanNow.current_yaw = yaw;
            HokanNow.previous_yaw = yaw;
        } else {
            HokanNow.position_remaining = 1.0f;
            HokanNow.previous_yaw = HokanNow.current_yaw;
            HokanNow.look_at_remaining = 1.0f;
            HokanNow.current_yaw = work->definition->current_yaw;
            if (work->previous_mode == GAME_CAMERA_MODE_FLOOR_FOLLOW) {
                if (x1_GameLoopState.camera_mode == GAME_CAMERA_MODE_FLOOR_FOLLOW &&
                    previous->current_yaw == work->definition->current_yaw) {
                    saved_look_at = &work->saved_look_at;
                    saved_position = &work->saved_position;
                    *saved_look_at = CamLookAtPos;
                    *saved_position = CamPosPos;
                    /* This pass moves the view by a whole logic frame at once, as in the original. */
                    hokanDt = 1.0f;
                    CameraType1Core();
                    hokanDt = x1_Step.dt;
                    work->translation[0] = saved_look_at->x - CamLookAtPos.x;
                    work->translation[1] = saved_look_at->y - CamLookAtPos.y;
                    work->translation[2] = saved_look_at->z - CamLookAtPos.z;
                    work->position_delta.x = saved_position->x - CamPosPos.x;
                    work->position_delta.y = saved_position->y - CamPosPos.y;
                    work->position_delta.z = saved_position->z - CamPosPos.z;
                    work->probe_delta.x =
                        __builtin_sqrtf(work->translation[0] * work->translation[0] +
                                        work->translation[1] * work->translation[1] +
                                        work->translation[2] * work->translation[2]);
                    work->probe_delta.y =
                        __builtin_sqrtf(work->position_delta.x * work->position_delta.x +
                                        work->position_delta.y * work->position_delta.y +
                                        work->position_delta.z * work->position_delta.z);
                    if (work->probe_delta.x < 0.5f && work->probe_delta.y < 0.5f) {
                        HokanNow.look_at_remaining = 0.0f;
                        HokanNow.position_remaining = 0.0f;
                    }
                }
            }
        }
    }
    if (x1_GameLoopState.camera_flags & GAME_CAMERA_FLAG_SNAP) {
        QuadwordCopy(&CamPlyPosOld, &work->target->position);
        QuadwordCopy(&CamLookAtPos, &work->target->position);
        if (work->definition->pedestal_mode == 0) {
            work->definition->angles.values[1] = work->definition->current_yaw;
            GetCameraPos(&CamPosPos.x, &CamLookAtPos.x, work->definition->angles.values);
        }
    }
    if ((x1_GameLoopState.camera_flags & GAME_CAMERA_FLAG_DISABLED) || x1_GameLoopState.camera_mode == GAME_CAMERA_MODE_OFF) {
        pre_mode = x1_GameLoopState.camera_mode;
        return;
    }
    if (pre_mode == GAME_CAMERA_MODE_OFF) {
        x1_GameLoopState.camera_flags |= GAME_CAMERA_FLAG_SNAP;
    }
    pre_mode = x1_GameLoopState.camera_mode;
    if (work->definition->pedestal_mode == 0) {
        int facing_changed;

        distance = work->target->rotation.w != 0.0f ? work->target->target_angle : CAMERA_NO_FACING;
        if (distance == CAMERA_NO_FACING || pa_0 == CAMERA_NO_FACING) {
            facing_changed = (pa_0 != distance);
        } else {
            float delta = distance - pa_0;

            while (delta > 3.1415927f) {
                delta -= 6.2831855f;
            }
            while (delta < -3.1415927f) {
                delta += 6.2831855f;
            }
            facing_changed = (__builtin_fabsf(delta) > 0.19634955f);
        }
        if (facing_changed) {
            pa_0 = distance;
            t_1 = 0;
            count = 0;
        } else {
            count = t_1;
            count++;
            t_1 = count;
        }
        if (distance == CAMERA_NO_FACING) {
            /* No facing: shrink the offset toward zero after second_mode frames. */
            offsetMove = work->definition->parameters.offset.second_mode < count ? CAMERA_OFFSET_TO_ZERO
                                                                                  : CAMERA_OFFSET_STILL;
        } else {
            /* Facing target: move the offset toward the definition offset rotated by the facing. */
            offsetMove = work->definition->parameters.offset.first_mode < count ? CAMERA_OFFSET_TO_FACING
                                                                                 : CAMERA_OFFSET_STILL;
        }
    }
    CameraWalkersSave();
    GameCameraMove(work);
    /* The camera went to its target at once this step: a cut, before the flag is cleared. */
    if (x1_GameLoopState.camera_flags & GAME_CAMERA_FLAG_SNAP) {
        x1_frame_camera_cut();
    }
    x1_GameLoopState.camera_flags &= GAME_CAMERA_FLAGS_KEEP_MASK;
}

/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */
const float x1_nearestCenterInitialDistance = 1000000.0f;

const float x1_oneThirdCornerSum = 0.3333333432674408f;

const float x1_oneThirdCentroid = 0.3333333432674408f;

const float x1_cameraLookAtMargin = 0.0099999997764825821f;

const float x1_cameraYawHalfTurn = 3.1415927410125732f;
