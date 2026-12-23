#include "common.h"
#include "shared.h"
#include "nml_filter_set.h"
#include "main/xgl_2.h"
#include "main/xgl_render.h"
#include "main/xgl_studio.h"
#include "quadword.h"
#include "engine/zgs_vec.h"
#include "x1_frame.h"
#include "x1_nml.h"
#include "zohar/zr.h"

/*
 * The model library's filters: full-picture and screen-space passes of the flush.
 *
 * The original wrote register lists for the drawing hardware into the frame's packet.
 * Here each pass draws at once into the frame being built, with the 2D interface and
 * the capture functions of the render services. The flush calls these functions from
 * its hooks, which have opened the target the pass draws into: the picture, or the
 * auxiliary target that stands for the flip buffer or the texture area.
 *
 * The original's buffers map as follows:
 *   - the flip buffer, which nmlFilterSetFrameToBuffer filled and the stealth filter, the
 *     back buffer and the Gnosis filter (with its capture switch) read: capture slot
 *     X1_FRAME_CAPTURE_FLIP
 *   - the buffer of the last finished picture, which the Gnosis filter reads without its
 *     capture switch: capture slot NML_FILTER_CAPTURE_PICTURE, taken when the filter draws
 *   - the texture area used as a target for the silhouette of a projected shadow: the
 *     auxiliary target the flush opens for it
 *
 * The mask of the render services is the top bit of the original's picture alpha, which
 * the destination alpha test read and FBA set.
 */

/* The capture of the picture that the Gnosis filter takes without its capture switch. */
#define NML_FILTER_CAPTURE_PICTURE X1_FRAME_CAPTURE_FILTER

/* The picture's top left corner in the original's drawing coordinates, four fraction bits. */
#define NML_FILTER_ORIGIN_X ((2048 - NML_FILTER_WIDTH / 2) * 16)
#define NML_FILTER_ORIGIN_Y ((2048 - NML_FILTER_HEIGHT / 2) * 16)
#define NML_FILTER_WIDTH 512
#define NML_FILTER_HEIGHT 448
/* The depth the filters' sprites and strips carry: the nearest. */
#define NML_FILTER_NEAR_DEPTH 0xffffffu

/* One stealth part: two joints, outline widths, end extensions and the longitudinal
 * stretch applied to each of the four cross-section rings. */
typedef struct NmlFilterStealthPart {
    int firstJoint;
    int secondJoint;
    unsigned char unmodeled_08[4];
    int sortClass;
    float firstWidth;
    float secondWidth;
    float firstExtension;
    float secondExtension;
    float longitudinalStretch[4];
} NmlFilterStealthPart;

/* Six cube faces, each as four corner indices. */
struct NmlFilterCubeFaces {
    int vertices[6][4];
};

/* Four integers in drawing units (x, y, u, v). */
typedef int NmlFilterGridVector[4];

enum { NML_GRID_X, NML_GRID_Y, NML_GRID_U, NML_GRID_V };

struct NmlFilterGridPoint {
    NmlFilterGridVector original;
    NmlFilterGridVector displaced;
};

/* One projected cube corner: the clip helper stores it as a Vector4, with the integer
 * screen coordinates in its lanes. */
typedef union NmlFilterScreenPoint {
    Vector4 vector;
    int coords[4];
} NmlFilterScreenPoint;

/* Base tint of the stealth outline (red, green, blue, unused). */
struct NmlStealthTint {
    float channels[4];
};

/* The ten stealth parts of a character, by its joints. */
static const NmlFilterStealthPart s_aStealthDat[10] = {
    {.firstJoint = 9,
     .secondJoint = 12,
     .sortClass = 1,
     .firstWidth = 0.18000000715255737f,
     .secondWidth = 0.18000000715255737f,
     .firstExtension = 0.0f,
     .secondExtension = -0.10000000149011612f,
     .longitudinalStretch = {1.0f, 0.94999998807907104f, 0.89999997615814209f, 0.60000002384185791f}},
    {.firstJoint = 1,
     .secondJoint = 2,
     .sortClass = 1,
     .firstWidth = 0.14000000059604645f,
     .secondWidth = 0.14000000059604645f,
     .firstExtension = 0.10000000149011612f,
     .secondExtension = 0.0f,
     .longitudinalStretch = {1.0f, 0.89999997615814209f, 0.69999998807907104f, 0.0f}},
    {.firstJoint = 2,
     .secondJoint = 3,
     .sortClass = 1,
     .firstWidth = 0.11999999731779099f,
     .secondWidth = 0.18000000715255737f,
     .firstExtension = -0.10000000149011612f,
     .secondExtension = 0.10000000149011612f,
     .longitudinalStretch = {1.0f, 0.89999997615814209f, 0.69999998807907104f, 0.0f}},
    {.firstJoint = 5,
     .secondJoint = 6,
     .sortClass = 1,
     .firstWidth = 0.14000000059604645f,
     .secondWidth = 0.14000000059604645f,
     .firstExtension = 0.10000000149011612f,
     .secondExtension = 0.0f,
     .longitudinalStretch = {1.0f, 0.89999997615814209f, 0.69999998807907104f, 0.0f}},
    {.firstJoint = 6,
     .secondJoint = 7,
     .sortClass = 1,
     .firstWidth = 0.11999999731779099f,
     .secondWidth = 0.18000000715255737f,
     .firstExtension = -0.10000000149011612f,
     .secondExtension = 0.10000000149011612f,
     .longitudinalStretch = {1.0f, 0.89999997615814209f, 0.69999998807907104f, 0.0f}},
    {.firstJoint = 12,
     .secondJoint = 13,
     .sortClass = 1,
     .firstWidth = 0.17000000178813934f,
     .secondWidth = 0.17000000178813934f,
     .firstExtension = -0.25f,
     .secondExtension = 0.05000000074505806f,
     .longitudinalStretch = {1.0f, 0.89999997615814209f, 0.69999998807907104f, 0.0f}},
    {.firstJoint = 15,
     .secondJoint = 17,
     .sortClass = 1,
     .firstWidth = 0.079999998211860657f,
     .secondWidth = 0.079999998211860657f,
     .firstExtension = 0.0f,
     .secondExtension = 0.0f,
     .longitudinalStretch = {1.0f, 0.89999997615814209f, 0.69999998807907104f, 0.0f}},
    {.firstJoint = 17,
     .secondJoint = 19,
     .sortClass = 1,
     .firstWidth = 0.090000003576278687f,
     .secondWidth = 0.090000003576278687f,
     .firstExtension = -0.0f,
     .secondExtension = 0.15000000596046448f,
     .longitudinalStretch = {1.0f, 0.89999997615814209f, 0.69999998807907104f, 0.0f}},
    {.firstJoint = 21,
     .secondJoint = 23,
     .sortClass = 1,
     .firstWidth = 0.079999998211860657f,
     .secondWidth = 0.079999998211860657f,
     .firstExtension = 0.0f,
     .secondExtension = 0.0f,
     .longitudinalStretch = {1.0f, 0.89999997615814209f, 0.69999998807907104f, 0.0f}},
    {.firstJoint = 23,
     .secondJoint = 25,
     .sortClass = 1,
     .firstWidth = 0.090000003576278687f,
     .secondWidth = 0.090000003576278687f,
     .firstExtension = -0.0f,
     .secondExtension = 0.15000000596046448f,
     .longitudinalStretch = {1.0f, 0.89999997615814209f, 0.69999998807907104f, 0.0f}}};

/* The single part of a model without the joints of a character: a segment through the
 * model's centre. */
static const NmlFilterStealthPart s_inStealthUnitDat = {
    .firstJoint = 10000,
    .secondJoint = 10000,
    .sortClass = 1,
    .firstWidth = 0.059999998658895493f,
    .secondWidth = 0.059999998658895493f,
    .firstExtension = 0.0f,
    .secondExtension = 0.0f,
    .longitudinalStretch = {1.0f, 0.94999998807907104f, 0.89999997615814209f, 0.60000002384185791f}};

/* The screen point of vector through the camera's view matrix, screen scale and offset
 * (zgs_vec_project_clip): x and y with 4 fraction bits, z whole, w 0. Returns the clip flags. */
static int _CurRotTransPersClip(Vector4 *destination, const StudioCamera *camera, const Vector4 *vector) {
    int32_t screen[4];
    int clipFlags;

    clipFlags =
        zgs_vec_project_clip(screen, camera->viewMatrix, camera->screenScale, camera->screenOffset, zgs_vec_load(vector));
    zgs_vec_store(destination, zgs_vec_load(screen));
    return clipFlags;
}

/* ---- Drawing helpers ---- */

/* The frame the filters draw into, or null without a session that renders. */
static ZrFrame *filter_frame(void) {
    const ZGameRunArgs *session = x1_frame_session();

    return (session != 0 && session->render != 0) ? x1_frame_current() : 0;
}

/* A vertex at a point of the original's drawing coordinates (x and y with four fraction
 * bits), with texture coordinates in texels with four fraction bits. A capture of the picture
 * holds the whole width of a picture wider than the original's: u counts from u_origin texels
 * (four fraction bits) left of the capture's left edge, over a capture u_width texels wide. */
static void filter_vertex_wide(Zr2dVertex *vertex, int x, int y, u32 z, int u, int v, u32 rgba, int u_origin,
                               int u_width) {
    float texels = (float)(u_width * 16);

    /* Never zero: the original picture's 512 texels, in sixteenths, when no width is given. */
    if (texels <= 0.0f) {
        texels = 8192.0f;
    }
    vertex->x = x - NML_FILTER_ORIGIN_X;
    vertex->y = y - NML_FILTER_ORIGIN_Y;
    vertex->z = z & 0xffffffu;
    vertex->rgba = rgba;
    vertex->s = (float)(u + u_origin) / texels;
    vertex->t = (float)v * (1.0f / (16.0f * NML_FILTER_HEIGHT));
    vertex->q = 1.0f;
    vertex->fog = 255;
}

/* A vertex with texture coordinates over a picture of the original's size. */
static void filter_vertex(Zr2dVertex *vertex, int x, int y, u32 z, int u, int v, u32 rgba) {
    vertex->x = x - NML_FILTER_ORIGIN_X;
    vertex->y = y - NML_FILTER_ORIGIN_Y;
    vertex->z = z & 0xffffffu;
    vertex->rgba = rgba;
    vertex->s = (float)u * (1.0f / (16.0f * NML_FILTER_WIDTH));
    vertex->t = (float)v * (1.0f / (16.0f * NML_FILTER_HEIGHT));
    vertex->q = 1.0f;
    vertex->fog = 255;
}

/* A sprite between two corners in pixels of the current target. */
static void filter_sprite(ZrFrame *frame, const ZrState *state, int x0, int y0, int x1, int y1, u32 rgba, u32 depth) {
    Zr2dVertex corners[2];

    memset(corners, 0, sizeof(corners));
    corners[0].x = x0 * 16;
    corners[0].y = y0 * 16;
    corners[1].x = x1 * 16;
    corners[1].y = y1 * 16;
    corners[1].s = corners[1].t = 1.0f;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].z = corners[1].z = depth & 0xffffffu;
    corners[0].rgba = corners[1].rgba = rgba;
    corners[0].fog = corners[1].fog = 255;
    zr_2d_set_state(frame, state);
    zr_2d_sprite(frame, corners);
}

/* A sprite over the whole picture, also one wider than the original's. */
static void filter_picture_sprite(ZrFrame *frame, ZrState *state, u32 rgba, u32 depth) {
    state->anchor = ZR_ANCHOR_FILL;
    filter_sprite(frame, state, 0, 0, NML_FILTER_WIDTH, NML_FILTER_HEIGHT, rgba, depth);
}

static u8 filter_fixed(float value) {
    int fixed = (int)value;

    return (u8)(fixed < 0 ? 0 : fixed > 255 ? 255 : fixed);
}

/* ---- The Gnosis filter ---- */

/* The part of a logic frame that the picture being drawn falls short of its end: the grid's
 * phase is shown that much earlier. 0 for a picture at the end of a logic frame. */
static float sGridLater = 0.0f;

void x1_nmlFilterSetLater(float later) {
    sGridLater = later;
}

/*
 * Draws the displaced 4 x 5 grid over the picture: the grid points move on circles whose
 * phase depends on count, and the grid is drawn as three triangle strips textured with an
 * earlier picture, blended with the filter alpha, only where the mask is set. flags holds
 * the model's other filter bits: with any of them the strips write color only, without
 * they write alpha too (which clears the mask under them).
 *
 * The grid covers the whole of a picture wider than the original's: its columns are spread
 * over the picture's width and read the picture at their own places, and the points swing as
 * far as in the original's picture.
 */
static void nmlModelSetFilterGunosys(const LayoutStore *model, int flags, int count) {
    struct NmlFilterGridPoint grid[4][5];
    Zr2dVertex strip[10];
    ZrFrame *frame = filter_frame();
    ZrState state;
    int row;
    int column;
    int width;

    if (frame == 0) {
        return;
    }
    width = x1_frame_picture_width();
    for (row = 0; row < 4; ++row) {
        for (column = 0; column < 5; ++column) {
            struct NmlFilterGridPoint *point = &grid[row][column];
            point->original[NML_GRID_X] = ((column * width / 4) + 1792) << 4;
            point->original[NML_GRID_Y] = ((row * NML_FILTER_HEIGHT / 3) + 1824) << 4;
            point->original[NML_GRID_U] = (column * width / 4) << 4;
            point->original[NML_GRID_V] = (row * NML_FILTER_HEIGHT / 3) << 4;
        }
    }
    /* Displace each grid point on a circle whose phase depends on count and grid index. */
    for (row = 0; row < 4; ++row) {
        for (column = 0; column < 5; ++column) {
            struct NmlFilterGridPoint *point = &grid[row][column];
            float phase = (float)((count + row * 4 + column) % 16) * 0.0625f;
            /* The wave has a period of 16 steps, so a phase before step 0 needs no wrap. */
            if (sGridLater != 0.0f) {
                phase = ((float)((count + row * 4 + column) % 16) - sGridLater) * 0.0625f;
            }
            float angle = (phase + phase) * 3.1415927f;
            float sine = x1_xglSin(angle);
            int displacementX = (int)(model->fields.filterAmplitude * sine);
            float cosine = x1_xglCos(angle);
            int displacementY = (int)(model->fields.filterAmplitude * cosine);
            displacementX = (column & 1) ? displacementX : -displacementX;
            displacementY = (column & 1) ? displacementY : -displacementY;
            point->displaced[NML_GRID_X] = point->original[NML_GRID_X] + displacementX;
            point->displaced[NML_GRID_U] = point->original[NML_GRID_U];
            point->displaced[NML_GRID_V] = point->original[NML_GRID_V];
            point->displaced[NML_GRID_Y] = point->original[NML_GRID_Y] + displacementY;
        }
    }

    /* With the capture switch (bit 2) the flip buffer holds the picture of the frame
     * before. Without it the original read the last finished picture. */
    if ((model->fields.packetFilterFlags & 4) == 0) {
        zr_target_capture(frame, NML_FILTER_CAPTURE_PICTURE);
    }
    zr_state_default(&state);
    state.blend = ZR_BLEND_FIXED;
    state.fixed_alpha = filter_fixed(model->fields.filterAlpha);
    state.depth_test = ZR_DEPTH_GEQUAL;
    state.depth_write = 0;
    state.mask_test = ZR_MASKTEST_WHERE_SET;
    if (flags) {
        state.color_mask = ZR_WRITE_RGB;
        state.mask_write = ZR_MASK_KEEP;
    } else {
        state.color_mask = ZR_WRITE_ALL;
        state.mask_write = ZR_MASK_CLEAR;
    }
    state.filter_linear = 1;
    state.clamp_u = state.clamp_v = 0;
    state.texture.kind = ZR_TEXTURE_CAPTURE;
    state.texture.slot =
        (model->fields.packetFilterFlags & 4) ? X1_FRAME_CAPTURE_FLIP : NML_FILTER_CAPTURE_PICTURE;
    /* The grid's points count from the left edge of the picture. */
    state.anchor = ZR_ANCHOR_PICTURE;
    zr_2d_set_state(frame, &state);

    /* One triangle strip per grid row, with two vertices per grid column. */
    for (row = 0; row < 3; ++row) {
        for (column = 0; column < 5; ++column) {
            const int *upper = grid[row][column].displaced;
            const int *lower = grid[row + 1][column].displaced;

            filter_vertex_wide(&strip[column * 2], upper[NML_GRID_X], upper[NML_GRID_Y], NML_FILTER_NEAR_DEPTH,
                               upper[NML_GRID_U], upper[NML_GRID_V], 0x00808080u, 0, width);
            filter_vertex_wide(&strip[column * 2 + 1], lower[NML_GRID_X], lower[NML_GRID_Y], NML_FILTER_NEAR_DEPTH,
                               lower[NML_GRID_U], lower[NML_GRID_V], 0x00808080u, 0, width);
        }
        zr_2d_strip(frame, strip, 10);
    }
}

/* ---- The stealth filter ---- */

/* The order of a stealth part's 14 points in its strip, and for each the three points
 * whose clip flags decide whether the triangle it ends is drawn (the original's third
 * entry for the twelfth point names points 4 and 5, not the two before it). */
static const unsigned char s_aStealthStrip[14] = {13, 12, 9, 8, 11, 10, 1, 0, 5, 4, 3, 2, 7, 6};
static const unsigned char s_aStealthClip[14][3] = {{13, 13, 13}, {12, 13, 13}, {9, 12, 13}, {8, 9, 12}, {11, 8, 9},
                                                    {10, 11, 8},  {1, 10, 11},  {0, 1, 10},  {5, 0, 1},  {4, 5, 0},
                                                    {3, 4, 5},    {2, 3, 4},    {7, 4, 5},   {6, 7, 4}};

/*
 * Draws the stealth parts, one strip each, textured with the flip buffer (the scene
 * before the alpha pass) at their own screen positions shifted, blended with the filter
 * alpha where the mask is set, then a tint over the picture where the mask is set.
 */
static void nmlModelSetFilterStealth(const LayoutStore *model, int flags) {
    struct NmlStealthTint baseTint = {{0.5f, 1.0f, 0.8f, 1.0f}};
    float outlineColor[3];
    const struct NmlStealthGeometry *geometry;
    Zr2dVertex triangles[12 * 3];
    Zr2dVertex points[14];
    ZrFrame *frame = filter_frame();
    ZrState state;
    int part;
    int index;
    u32 tint;

    (void)flags;
    if (frame == 0) {
        return;
    }
    zr_state_default(&state);
    state.blend = ZR_BLEND_FIXED;
    state.fixed_alpha = filter_fixed(model->fields.filterAlpha);
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 0;
    state.mask_test = ZR_MASKTEST_WHERE_SET;
    state.color_mask = ZR_WRITE_RGB;
    state.mask_write = ZR_MASK_KEEP;
    state.filter_linear = 1;
    state.clamp_u = state.clamp_v = 0;
    state.texture.kind = ZR_TEXTURE_CAPTURE;
    state.texture.slot = X1_FRAME_CAPTURE_FLIP;
    zr_2d_set_state(frame, &state);

    for (part = 0; part < model->fields.stealthEntryCount; part++) {
        int count = 0;

        geometry = model->fields.stealthParts[part];
        if (geometry == 0) {
            continue;
        }
        for (index = 0; index < 14; index++) {
            int point = s_aStealthStrip[index];

            /* The texels count from the left edge of the picture, also a wider one: the part's
             * builder takes the frame's own width out of them. */
            filter_vertex_wide(&points[index], geometry->xyz[point].x, geometry->xyz[point].y,
                               (u32)geometry->xyz[point].z, geometry->uv[point].u, geometry->uv[point].v, 0x00808080u,
                               0, x1_frame_picture_width());
        }
        /* A point whose three clip flags are all 4 ends a triangle that is drawn; 12
         * marks a point outside the picture, which only moves the strip on. */
        for (index = 2; index < 14; index++) {
            const unsigned char *clip = s_aStealthClip[index];
            int flagsOr = geometry->uv[clip[0]].clipFlags | geometry->uv[clip[1]].clipFlags |
                          geometry->uv[clip[2]].clipFlags;

            if (flagsOr != 4) {
                continue;
            }
            triangles[count++] = points[index - 2];
            triangles[count++] = points[index - 1];
            triangles[count++] = points[index];
        }
        zr_2d_triangles(frame, triangles, count);
    }

    /* The tint over the picture, drawn once after all parts. Its alpha of 0 clears the mask. */
    outlineColor[0] = baseTint.channels[0] * 128.0f;
    outlineColor[1] = baseTint.channels[1] * 128.0f;
    outlineColor[2] = baseTint.channels[2] * 128.0f;
    tint = (u32)(int)outlineColor[0] | ((u32)(int)outlineColor[1] << 8) | ((u32)(int)outlineColor[2] << 16);
    zr_state_default(&state);
    state.blend = ZR_BLEND_FIXED;
    state.fixed_alpha = filter_fixed(model->fields.filterAmplitude);
    state.depth_test = ZR_DEPTH_ALWAYS;
    state.depth_write = 0;
    state.mask_test = ZR_MASKTEST_WHERE_SET;
    state.color_mask = ZR_WRITE_ALL;
    state.mask_write = ZR_MASK_CLEAR;
    filter_picture_sprite(frame, &state, tint, NML_FILTER_NEAR_DEPTH);
}

/* A joint's place in the world: the inverse of the joint's constant matrix (whose
 * rotation is orthonormal) applied to the origin, through the joint's skin matrix and the
 * model's placement. */
static void _WeightToGlobalPlaceVec(Vector4 *destination, const float place[4][4], const float jointMatrix[4][4],
                                    const float jointAuxMatrix[4][4]) {
    const float *translation = jointAuxMatrix[3];
    float local[4];
    float skinned[4];
    int lane;

    for (lane = 0; lane < 3; lane++) {
        local[lane] = -(jointAuxMatrix[lane][0] * translation[0] + jointAuxMatrix[lane][1] * translation[1] +
                        jointAuxMatrix[lane][2] * translation[2]);
    }
    local[3] = 1.0f;
    for (lane = 0; lane < 4; lane++) {
        skinned[lane] = jointMatrix[0][lane] * local[0] + jointMatrix[1][lane] * local[1] +
                        jointMatrix[2][lane] * local[2] + jointMatrix[3][lane] * local[3];
    }
    destination->x = place[0][0] * skinned[0] + place[1][0] * skinned[1] + place[2][0] * skinned[2] + place[3][0];
    destination->y = place[0][1] * skinned[0] + place[1][1] * skinned[1] + place[2][1] * skinned[2] + place[3][1];
    destination->z = place[0][2] * skinned[0] + place[1][2] * skinned[1] + place[2][2] * skinned[2] + place[3][2];
    destination->w = place[0][3] * skinned[0] + place[1][3] * skinned[1] + place[2][3] * skinned[2] + place[3][3];
}

static float _VectorLengthSQ(const Vector4 *first, const Vector4 *second) {
    float lengthSq;

    lengthSq = zgs_vec_distance_squared_xyz(zgs_vec_load(first), zgs_vec_load(second));
    return lengthSq;
}

/* The bits kept of a stealth point's u: texels with four fraction bits, up to 2047 texels. */
#define NML_STEALTH_U_MASK 0x7fff

/* Offset one outline vertex across the bone by a signed width. */
#define NML_STEALTH_EDGE(vertex, center, centerY, depth, sign, width)                                                  \
    {                                                                                                                  \
        geometry->xyz[vertex].x = (int)((float)geometry->xyz[center].x sign side.y * (width));                         \
        geometry->xyz[vertex].y = (int)((centerY)sign side.x * (width));                                               \
        geometry->xyz[vertex].z = (depth);                                                                             \
    }

#define NML_STEALTH_EDGE_UV(vertex, center, centerY, sign, width)                                                      \
    {                                                                                                                  \
        geometry->uv[vertex].u = (int)((float)geometry->xyz[center].x sign side.y * (width));                          \
        geometry->uv[vertex].v = (int)((centerY)sign side.x * (width));                                                \
    }

/* Blend a centre vertex with an outline vertex. */
#define NML_STEALTH_BAND(vertex, center, centerY, depth, edge)                                                         \
    {                                                                                                                  \
        geometry->xyz[vertex].x =                                                                                      \
            (int)((float)geometry->xyz[center].x * weight + (float)geometry->xyz[edge].x * (1.0f - weight));           \
        geometry->xyz[vertex].y = (int)((centerY) * weight + (float)geometry->xyz[edge].y * (1.0f - weight));          \
        geometry->xyz[vertex].z = (depth);                                                                             \
    }

#define NML_STEALTH_BAND_UV(vertex, center, centerY, edge)                                                             \
    {                                                                                                                  \
        geometry->uv[vertex].u =                                                                                       \
            (int)((float)geometry->xyz[center].x * weight + (float)geometry->xyz[edge].x * (1.0f - weight));           \
        geometry->uv[vertex].v = (int)((centerY) * weight + (float)geometry->xyz[edge].y * (1.0f - weight));           \
    }

/* Push a vertex along the bone by the ring's longitudinal stretch. */
#define NML_STEALTH_EXTEND_XYZ(vertex, sign, amount)                                                                   \
    {                                                                                                                  \
        geometry->xyz[vertex].x += (int)(sign longitudinal.x * (amount));                                              \
        geometry->xyz[vertex].y += (int)(sign longitudinal.y * (amount));                                              \
    }

#define NML_STEALTH_EXTEND_UV(vertex, sign, amount)                                                                    \
    {                                                                                                                  \
        geometry->uv[vertex].u += (int)(sign longitudinal.x * (amount));                                               \
        geometry->uv[vertex].v += (int)(sign longitudinal.y * (amount));                                               \
    }

/* Interpolate the endpoint outside a screen edge in both texture and screen
 * coordinates. */
#define NML_STEALTH_CLIP_ENDPOINT(numerator, denominator)                                                              \
    {                                                                                                                  \
        float fraction = __builtin_fabsf(zgs_console_div((float)(numerator), (float)(denominator)));                   \
        float complement = 1.0f - fraction;                                                                            \
        uv[outside].u = (int)(fraction * (float)uv[1 - outside].u + complement * (float)uv[outside].u);                \
        uv[outside].v = (int)(fraction * (float)uv[1 - outside].v + complement * (float)uv[outside].v);                \
        xyz[outside].x = (int)(fraction * (float)xyz[1 - outside].x + complement * (float)xyz[outside].x);             \
        xyz[outside].y = (int)(fraction * (float)xyz[1 - outside].y + complement * (float)xyz[outside].y);             \
    }

/* Builds the stealth outline geometry for one part from its two joints (or a fallback
 * segment), then projects it and clips it against the frame edges. The geometry lives in
 * the library's frame memory; a part without memory is left out. */
void x1_nmlFilterStealthMake(int partIndex, StudioCamera *camera, LayoutStore *model, float widthScale) {
    Vector4 direction;
    Vector4 side;
    struct {
        float x;
        float y;
    } longitudinal;
    Vector4 center;
    Vector4 fallback;
    struct {
        int left;
        int right;
        int top;
        int bottom;
    } clipBounds;
    NmlModel *jointModel = model->fields.model;
    struct NmlStealthGeometry *geometry;
    const NmlFilterStealthPart *descriptor;
    Vector4 *firstEndpoint;
    float firstY;
    float secondY;
    float weight;
    int firstDepth;
    int secondDepth;
    int jointCount;
    int index;
    int frameWidth = x1_sRender.reso.frame_width;
    int frameHeight = x1_sRender.reso.frame_height;
    union NmlStealthUV *uv;

    /* Endpoints come from the two joints, or from the model centre when a joint index is out of range. */
    geometry = x1_nml_frame_alloc(sizeof(*geometry));
    model->fields.stealthParts[partIndex] = geometry;
    if (geometry == 0) {
        return;
    }
    firstEndpoint = &geometry->endpoints[0];
    jointCount = model->fields.model->sampleCount;
    descriptor = &s_aStealthDat[partIndex];
    if (descriptor->firstJoint < jointCount && descriptor->secondJoint < jointCount) {
        const Matrix4 *skin = (const Matrix4 *)((const unsigned char *)jointModel + jointModel->skinMatrixOffset);
        const Matrix4 *constant = (const Matrix4 *)((const unsigned char *)jointModel + jointModel->jointMatrixOffset);

        _WeightToGlobalPlaceVec(firstEndpoint, model->fields.place, skin[descriptor->firstJoint],
                                constant[descriptor->firstJoint]);
        _WeightToGlobalPlaceVec(&geometry->endpoints[1], model->fields.place, skin[descriptor->secondJoint],
                                constant[descriptor->secondJoint]);
    } else {
        descriptor = &s_inStealthUnitDat;
        QuadwordCopy(&fallback, &model->fields.center);
        fallback.y -= fallback.w * 0.3f;
        QuadwordCopy(firstEndpoint, &fallback);
        fallback.y += fallback.w * 0.6f;
        QuadwordCopy(&geometry->endpoints[1], &fallback);
    }

    zgs_vec_store(&center, zgs_vec_add_xyz(zgs_vec_load(firstEndpoint), zgs_vec_load(&geometry->endpoints[1])));
    x1_xglVectorScaleXYZ(&center, &center, 0.5f);
    geometry->sortClass = (float)descriptor->sortClass;
    firstEndpoint->w = _VectorLengthSQ(&camera->position.vector, &center);
    if (descriptor->firstExtension != 0.0f) {
        zgs_vec_store(&direction, zgs_vec_sub_xyz(zgs_vec_load(&geometry->endpoints[1]), zgs_vec_load(firstEndpoint)));
        x1_xglVectorNormal(&direction, &direction);
        firstEndpoint->x -= direction.x * descriptor->firstExtension;
        firstEndpoint->y -= direction.y * descriptor->firstExtension;
        firstEndpoint->z -= direction.z * descriptor->firstExtension;
    }
    if (descriptor->secondExtension != 0.0f) {
        zgs_vec_store(&direction, zgs_vec_sub_xyz(zgs_vec_load(&geometry->endpoints[1]), zgs_vec_load(firstEndpoint)));
        x1_xglVectorNormal(&direction, &direction);
        geometry->endpoints[1].x += direction.x * descriptor->secondExtension;
        geometry->endpoints[1].y += direction.y * descriptor->secondExtension;
        geometry->endpoints[1].z += direction.z * descriptor->secondExtension;
    }

    _CurRotTransPersClip(&geometry->xyz[0].vector, camera, firstEndpoint);
    _CurRotTransPersClip(&geometry->xyz[1].vector, camera, &geometry->endpoints[1]);
    direction.x = (float)geometry->xyz[1].x - (float)geometry->xyz[0].x;
    direction.y = (float)geometry->xyz[1].y - (float)geometry->xyz[0].y;
    direction.z = 0.0f;
    x1_xglVectorNormal(&direction, &direction);
    side.z = x1_xglAtan2(direction.x, direction.y);
    side.x = widthScale * x1_xglCos(side.z + 1.5707964f);
    side.y = widthScale * x1_xglSin(side.z + 1.5707964f);
    firstY = (float)geometry->xyz[0].y;
    firstDepth = geometry->xyz[0].z;
    secondDepth = geometry->xyz[1].z;
    secondY = (float)geometry->xyz[1].y;

    /* Outline vertices on both sides of the segment, then blended rings between them. */
    NML_STEALTH_EDGE(6, 0, firstY, firstDepth, -, descriptor->firstWidth);
    NML_STEALTH_EDGE(12, 0, firstY, firstDepth, +, descriptor->firstWidth);
    NML_STEALTH_EDGE(7, 1, secondY, secondDepth, -, descriptor->secondWidth);
    NML_STEALTH_EDGE(13, 1, secondY, secondDepth, +, descriptor->secondWidth);
    NML_STEALTH_EDGE_UV(6, 0, firstY, -, descriptor->firstWidth);
    NML_STEALTH_EDGE_UV(12, 0, firstY, +, descriptor->firstWidth);
    NML_STEALTH_EDGE_UV(7, 1, secondY, -, descriptor->secondWidth);
    NML_STEALTH_EDGE_UV(13, 1, secondY, +, descriptor->secondWidth);
    weight = 0.75f;
    NML_STEALTH_BAND(4, 0, firstY, firstDepth, 6);
    NML_STEALTH_BAND(10, 0, firstY, firstDepth, 12);
    NML_STEALTH_BAND(5, 1, secondY, secondDepth, 7);
    NML_STEALTH_BAND(11, 1, secondY, secondDepth, 13);
    weight = 0.9f;
    NML_STEALTH_BAND_UV(4, 0, firstY, 6);
    NML_STEALTH_BAND_UV(10, 0, firstY, 12);
    NML_STEALTH_BAND_UV(5, 1, secondY, 7);
    NML_STEALTH_BAND_UV(11, 1, secondY, 13);
    weight = 0.5f;
    NML_STEALTH_BAND(2, 0, firstY, firstDepth, 6);
    NML_STEALTH_BAND(8, 0, firstY, firstDepth, 12);
    NML_STEALTH_BAND(3, 1, secondY, secondDepth, 7);
    NML_STEALTH_BAND(9, 1, secondY, secondDepth, 13);
    weight = 0.7f;
    NML_STEALTH_BAND_UV(2, 0, firstY, 6);
    NML_STEALTH_BAND_UV(8, 0, firstY, 12);
    NML_STEALTH_BAND_UV(3, 1, secondY, 7);
    NML_STEALTH_BAND_UV(9, 1, secondY, 13);

    longitudinal.x = direction.x * descriptor->firstWidth * widthScale;
    longitudinal.y = direction.y * descriptor->firstWidth * widthScale;
    NML_STEALTH_EXTEND_XYZ(0, -, descriptor->longitudinalStretch[0]);
    NML_STEALTH_EXTEND_XYZ(1, +, descriptor->longitudinalStretch[0]);
    geometry->uv[0].u = geometry->xyz[0].x;
    geometry->uv[0].v = geometry->xyz[0].y;
    geometry->uv[1].u = geometry->xyz[1].x;
    geometry->uv[1].v = geometry->xyz[1].y;
    NML_STEALTH_EXTEND_XYZ(4, -, descriptor->longitudinalStretch[1]);
    NML_STEALTH_EXTEND_XYZ(5, +, descriptor->longitudinalStretch[1]);
    NML_STEALTH_EXTEND_XYZ(10, -, descriptor->longitudinalStretch[1]);
    NML_STEALTH_EXTEND_XYZ(11, +, descriptor->longitudinalStretch[1]);
    NML_STEALTH_EXTEND_UV(4, -, descriptor->longitudinalStretch[1]);
    NML_STEALTH_EXTEND_UV(5, +, descriptor->longitudinalStretch[1]);
    NML_STEALTH_EXTEND_UV(10, -, descriptor->longitudinalStretch[1]);
    NML_STEALTH_EXTEND_UV(11, +, descriptor->longitudinalStretch[1]);
    NML_STEALTH_EXTEND_XYZ(2, -, descriptor->longitudinalStretch[2]);
    NML_STEALTH_EXTEND_XYZ(3, +, descriptor->longitudinalStretch[2]);
    NML_STEALTH_EXTEND_XYZ(8, -, descriptor->longitudinalStretch[2]);
    NML_STEALTH_EXTEND_XYZ(9, +, descriptor->longitudinalStretch[2]);
    NML_STEALTH_EXTEND_UV(2, -, descriptor->longitudinalStretch[2]);
    NML_STEALTH_EXTEND_UV(3, +, descriptor->longitudinalStretch[2]);
    NML_STEALTH_EXTEND_UV(8, -, descriptor->longitudinalStretch[2]);
    NML_STEALTH_EXTEND_UV(9, +, descriptor->longitudinalStretch[2]);
    NML_STEALTH_EXTEND_XYZ(6, -, descriptor->longitudinalStretch[3]);
    NML_STEALTH_EXTEND_XYZ(7, +, descriptor->longitudinalStretch[3]);
    NML_STEALTH_EXTEND_XYZ(12, -, descriptor->longitudinalStretch[3]);
    NML_STEALTH_EXTEND_XYZ(13, +, descriptor->longitudinalStretch[3]);
    NML_STEALTH_EXTEND_UV(6, -, descriptor->longitudinalStretch[3]);
    NML_STEALTH_EXTEND_UV(7, +, descriptor->longitudinalStretch[3]);
    NML_STEALTH_EXTEND_UV(12, -, descriptor->longitudinalStretch[3]);
    NML_STEALTH_EXTEND_UV(13, +, descriptor->longitudinalStretch[3]);

    /* Shift the UVs by the frame size offset and mark each of the 14 vertices with clip flag 4. */
    uv = &geometry->uv[0];
    for (index = 0; index < 14; index++, uv++) {
        uv->u -= (4096 - frameWidth) * 8;
        uv->v -= (4096 - frameHeight) * 8;
        uv->clipFlags = 4;
    }
    /* Clip each segment against the left, top, right and bottom frame edges. */
    uv = &geometry->uv[0];
    {
        union NmlStealthXYZ *xyz = &geometry->xyz[0];

        for (index = 0; index < 7; index++, xyz += 2, uv += 2) {
            int outside;

            /* The frame's width is the picture's own, so the bounds are the sides of a wider
             * picture too. */
            clipBounds.left = 16;
            clipBounds.right = (frameWidth - 1) << 4;
            clipBounds.bottom = (frameHeight - 1) << 4;
            clipBounds.top = 16;
            if (xyz[0].z < 0) {
                uv[0].clipFlags = 12;
            }
            if (xyz[1].z < 0) {
                uv[1].clipFlags = 12;
            }
            if (uv[0].u < clipBounds.left && uv[1].u < clipBounds.left) {
                uv[0].clipFlags = 12;
                uv[1].clipFlags = 12;
            }
            if (uv[0].v < clipBounds.top && uv[1].v < clipBounds.top) {
                uv[0].clipFlags = 12;
                uv[1].clipFlags = 12;
            }
            if (uv[0].u > clipBounds.right && uv[1].u > clipBounds.right) {
                uv[0].clipFlags = 12;
                uv[1].clipFlags = 12;
            }
            if (uv[0].v > clipBounds.bottom && uv[1].v > clipBounds.bottom) {
                uv[0].clipFlags = 12;
                uv[1].clipFlags = 12;
            }

            outside = 0;
            if ((uv[0].u < clipBounds.left && uv[1].u > clipBounds.left) ||
                (outside = (uv[1].u < clipBounds.left && uv[0].u > clipBounds.left)) != 0) {
                NML_STEALTH_CLIP_ENDPOINT(uv[outside].u, uv[1 - outside].u - uv[outside].u);
            }
            outside = 0;
            if ((uv[0].v < clipBounds.top && uv[1].v > clipBounds.top) ||
                (outside = (uv[1].v < clipBounds.top && uv[0].v > clipBounds.top)) != 0) {
                NML_STEALTH_CLIP_ENDPOINT(uv[outside].v, uv[1 - outside].v - uv[outside].v);
            }
            outside = 0;
            if ((uv[0].u > clipBounds.right && uv[1].u < clipBounds.right) ||
                (outside = (uv[1].u > clipBounds.right && uv[0].u < clipBounds.right)) != 0) {
                NML_STEALTH_CLIP_ENDPOINT(uv[outside].u - clipBounds.right, uv[outside].u - uv[1 - outside].u);
            }
            outside = 0;
            if ((uv[0].v > clipBounds.bottom && uv[1].v < clipBounds.bottom) ||
                (outside = (uv[1].v > clipBounds.bottom && uv[0].v < clipBounds.bottom)) != 0) {
                NML_STEALTH_CLIP_ENDPOINT(uv[outside].v - clipBounds.bottom, uv[outside].v - uv[1 - outside].v);
            }
            /* The original kept 13 bits of both, the 512 texels of its picture's width. A wider
             * picture has more texels across, so u keeps two bits more. */
            uv[0].u &= NML_STEALTH_U_MASK;
            uv[0].v &= 0x1fff;
            uv[1].u &= NML_STEALTH_U_MASK;
            uv[1].v &= 0x1fff;
        }
    }
}

#undef NML_STEALTH_EDGE
#undef NML_STEALTH_EDGE_UV
#undef NML_STEALTH_BAND
#undef NML_STEALTH_BAND_UV
#undef NML_STEALTH_EXTEND_XYZ
#undef NML_STEALTH_EXTEND_UV
#undef NML_STEALTH_CLIP_ENDPOINT

/* Draws the filter of each bit set in model->fields.packetFilterFlags: bit 0 the Gnosis
 * grid, bit 1 the stealth strips. Each one gets the bits not yet handled. */
void x1_nmlFilterSetPacket(LayoutStore *model, int count) {
    int flags;
    int i;

    flags = model->fields.packetFilterFlags;
    for (i = 0; i < 31; i++) {
        switch (flags & (1 << i)) {
        case 1:
            flags &= ~1;
            nmlModelSetFilterGunosys(model, flags, count);
            break;
        case 2:
            flags &= ~2;
            nmlModelSetFilterStealth(model, flags);
            break;
        }
    }
}

/* Copies the picture into the flip buffer: the capture slot that stands for it. The
 * original copied the buffer at displayBufferBase, which is the picture being drawn. */
void x1_nmlFilterSetFrameToBuffer(int displayBufferBase) {
    ZrFrame *frame = filter_frame();

    (void)displayBufferBase;
    if (frame != 0) {
        zr_target_capture(frame, X1_FRAME_CAPTURE_FLIP);
    }
}

/* Copies the flip buffer back over the picture. */
void x1_nmlFilterSetBufferToFrame(int frameBufferBase) {
    ZrFrame *frame = filter_frame();

    (void)frameBufferBase;
    if (frame != 0) {
        zr_fx_draw_capture(frame, X1_FRAME_CAPTURE_FLIP, 0, 0, 0x80808080u);
    }
}

/* Draws the flip buffer over the picture as one sprite: blended with opacity as its fixed
 * alpha below 1, copied at 1. The depth is not written. */
void x1_nmlFilterSetBufferRender(float opacity) {
    ZrFrame *frame = filter_frame();
    ZrState state;

    if (frame == 0) {
        return;
    }
    zr_state_default(&state);
    if (opacity < 1.0f) {
        state.blend = ZR_BLEND_FIXED;
        state.fixed_alpha = filter_fixed(opacity * 128.0f);
    }
    state.depth_write = 0;
    state.texture_alpha = 1;
    zr_fx_draw_capture(frame, X1_FRAME_CAPTURE_FLIP, &state, 0, 0x80808080u);
}

/* A sprite over the picture that leaves the color as it is and writes the alpha 1, which
 * clears the mask everywhere. */
void x1_nmlFilterSetFrameAlphaClear(void) {
    ZrFrame *frame = filter_frame();
    ZrState state;

    if (frame == 0) {
        return;
    }
    zr_state_default(&state);
    state.depth_write = 0;
    state.color_mask = ZR_WRITE_A;
    state.mask_write = ZR_MASK_CLEAR;
    filter_picture_sprite(frame, &state, 0x01000000u, 0);
}

/* Clears the upper 512 x 224 pixels of the texture area, the target of a silhouette, to
 * black with the alpha 128 (mask set). frameBase is not used. */
void x1_nmlFilterSetTexClear(int frameBase) {
    ZrFrame *frame = filter_frame();
    ZrState state;

    (void)frameBase;
    if (frame == 0) {
        return;
    }
    zr_state_default(&state);
    state.depth_write = 0;
    state.mask_write = ZR_MASK_SET;
    filter_sprite(frame, &state, 0, 0, NML_FILTER_WIDTH, NML_FILTER_HEIGHT / 2, 0x80000000u, 0);
}

/* Clears the flip buffer, the target of a BACK_CLEAR group, without depth test or depth
 * writes. */
void x1_nmlFilterBackClear(void) {
    ZrFrame *frame = filter_frame();
    ZrState state;

    if (frame == 0) {
        return;
    }
    zr_state_default(&state);
    state.depth_write = 0;
    state.mask_write = ZR_MASK_CLEAR;
    state.anchor = ZR_ANCHOR_PICTURE;
    filter_sprite(frame, &state, 0, 0, x1_frame_picture_width(), NML_FILTER_HEIGHT, 0, 0);
}

/* Adds the flip buffer (the auxiliary target a BACK_CLEAR group was drawn into) to the
 * picture with the fixed alpha model->fields.circleShadowScale (the copy of the model's
 * transparency that nmlModelSetTransparency keeps) times 128, filtered, without depth
 * test or depth writes. Does nothing when model is null. */
void x1_nmlFilterSetFlatRender(LayoutStore *model) {
    ZrFrame *frame = filter_frame();
    ZrState state;

    if (model == 0 || frame == 0) {
        return;
    }
    zr_state_default(&state);
    state.blend = ZR_BLEND_FIXED_ADD;
    state.fixed_alpha = filter_fixed(model->fields.circleShadowScale * 128.0f);
    state.depth_write = 0;
    state.filter_linear = 1;
    state.texture.kind = ZR_TEXTURE_AUX;
    state.anchor = ZR_ANCHOR_PICTURE;
    filter_sprite(frame, &state, 0, 0, x1_frame_picture_width(), NML_FILTER_HEIGHT, 0x80808080u, 0);
}

/*
 * Finishes the silhouette in the texture area (the open auxiliary target, upper 512 x 224
 * pixels): the silhouette's pixels (mask clear: the silhouette pass wrote alpha 110) get
 * grey with the shadow strength, 128 - texMapSize * textureTransparency, as alpha, and a
 * black border with alpha 128 closes the left 256 pixels.
 *
 * The original then copied the left half of the area into the right half (two sprites
 * that read the area they drew into). Nothing reads the right half: the projected texture
 * pass (nml_projection_of in nml_model_set.c) samples the region that
 * nmlModelCalcEntryProjectMap set, 256 x 224 texels from the area's corner, with the region
 * clamp of nmlModelSetProreal's CLAMP word, and no other pass samples the area. The copy
 * is left out.
 */
void x1_nmlFilterSetTexFillDraw(int frameBase, LayoutStore *model) {
    ZrFrame *frame = filter_frame();
    ZrState state;
    Zr2dVertex lines[8];
    float fillScale = 128.0f;
    float mapAlpha;
    float fillWeight;
    u32 alpha;
    static const int border[5][2] = {{255, 0}, {0, 0}, {0, 223}, {255, 223}, {255, 0}};
    int i;

    (void)frameBase;
    if (frame == 0) {
        return;
    }
    mapAlpha = (float)model->fields.texMapSize;
    fillWeight = model->fields.textureTransparency;
    alpha = (u32)zgs_console_to_uint(fillScale - ((fillScale - (fillScale - mapAlpha)) * fillWeight)) & 0xff;

    /* Fill pass: where the mask is clear, color 128 and the shadow strength as alpha. */
    zr_state_default(&state);
    state.depth_write = 0;
    state.mask_test = ZR_MASKTEST_WHERE_CLEAR;
    state.mask_write = alpha >= 128 ? ZR_MASK_SET : ZR_MASK_KEEP;
    filter_sprite(frame, &state, 0, 0, NML_FILTER_WIDTH, NML_FILTER_HEIGHT / 2, (alpha << 24) | 0x808080u, 0);

    /* The border: a line strip around the left half, black with alpha 128. */
    zr_state_default(&state);
    state.depth_write = 0;
    state.mask_write = ZR_MASK_SET;
    zr_2d_set_state(frame, &state);
    for (i = 0; i < 4; i++) {
        Zr2dVertex *pair = &lines[i * 2];

        memset(pair, 0, 2 * sizeof(*pair));
        pair[0].x = border[i][0] * 16;
        pair[0].y = border[i][1] * 16;
        pair[1].x = border[i + 1][0] * 16;
        pair[1].y = border[i + 1][1] * 16;
        pair[0].rgba = pair[1].rgba = 0x80000000u;
        pair[0].q = pair[1].q = 1.0f;
        pair[0].fog = pair[1].fog = 255;
    }
    zr_2d_lines(frame, lines, 8);
}

/*
 * Marks with the mask the pixels whose scene surface lies inside the box between minimum
 * and maximum: the mask is cleared over the picture, set where a face toward the camera
 * lies in front of the surface, and cleared again where a face away from the camera
 * does. Faces that need clipping are left out; the return value is 1 when any was, and
 * the receivers are then drawn without the mask test.
 */
int x1_nmlFilterSetVolumeCubeRender(Vector4 *minimum, Vector4 *maximum) {
    int facingCamera[6];
    Vector4 corners[8];
    NmlFilterScreenPoint projected[8];
    int vertexClip[8];
    int faceClip[6];
    struct NmlFilterCubeFaces faces;
    int needsClipping;
    StudioCamera *camera;
    DoublewordVector4 *cameraPosition;
    ZrFrame *frame = filter_frame();
    ZrState state;
    int iteration;
    int pass;

    camera = x1_xglStudioGetActiveCamera();
    needsClipping = 0;
    memset(facingCamera, 0, sizeof(facingCamera));
    cameraPosition = &camera->position;
    memset(faceClip, 0, sizeof(faceClip));
    faces = (struct NmlFilterCubeFaces){
        .vertices = {{1, 0, 5, 4}, {3, 2, 7, 6}, {0, 3, 4, 7}, {2, 1, 6, 5}, {0, 1, 3, 2}, {6, 5, 7, 4}}};

    corners[0].z = corners[3].z = corners[4].z = corners[7].z = minimum->z;
    corners[1].z = corners[2].z = corners[5].z = corners[6].z = maximum->z;
    corners[0].x = corners[1].x = corners[4].x = corners[5].x = minimum->x;
    corners[3].x = corners[2].x = corners[7].x = corners[6].x = maximum->x;
    corners[4].y = corners[5].y = corners[6].y = corners[7].y = minimum->y;
    corners[0].y = corners[1].y = corners[2].y = corners[3].y = maximum->y;
    for (iteration = 0; iteration < 8; iteration++) {
        corners[iteration].w = 1.0f;
    }

    /* Flag each face by where the camera position lies relative to the box bounds:
     * 1 for a face that turns away from the camera. */
    if (minimum->x < cameraPosition->vector.x)
        facingCamera[0] = 1;
    if (cameraPosition->vector.x < maximum->x)
        facingCamera[1] = 1;
    if (minimum->z < cameraPosition->vector.z)
        facingCamera[2] = 1;
    if (cameraPosition->vector.z < maximum->z)
        facingCamera[3] = 1;
    if (minimum->y < cameraPosition->vector.y)
        facingCamera[5] = 1;
    if (cameraPosition->vector.y < maximum->y)
        facingCamera[4] = 1;

    for (iteration = 0; iteration < 8; iteration++) {
        vertexClip[iteration] = _CurRotTransPersClip(&projected[iteration].vector, camera, &corners[iteration]);
    }
    for (iteration = 0; iteration < 6; iteration++) {
        const int *vertices = faces.vertices[iteration];

        faceClip[iteration] =
            vertexClip[vertices[0]] + vertexClip[vertices[1]] + vertexClip[vertices[2]] + vertexClip[vertices[3]];
    }

    if (frame != 0) {
        /* Clear the mask over the picture: alpha 0 with the color masked. */
        zr_state_default(&state);
        state.depth_write = 0;
        state.color_mask = ZR_WRITE_A;
        state.mask_write = ZR_MASK_CLEAR;
        filter_picture_sprite(frame, &state, 0, 0);
    }

    /* Faces toward the camera set the mask where they pass the depth test, then the
     * faces away from it clear it. Only the mask is written. */
    for (pass = 0; pass < 2; pass++) {
        if (frame != 0) {
            zr_state_default(&state);
            state.depth_test = ZR_DEPTH_GEQUAL;
            state.depth_write = 0;
            state.color_mask = 0;
            state.mask_write = pass == 0 ? ZR_MASK_SET : ZR_MASK_CLEAR;
            zr_2d_set_state(frame, &state);
        }
        for (iteration = 0; iteration < 6; iteration++) {
            if ((facingCamera[iteration] != 0) != (pass != 0)) {
                continue;
            }
            if (faceClip[iteration] != 0) {
                needsClipping = 1;
            } else if (frame != 0) {
                Zr2dVertex strip[4];
                int corner;

                for (corner = 0; corner < 4; corner++) {
                    const int *point = projected[faces.vertices[iteration][corner]].coords;

                    filter_vertex(&strip[corner], point[0], point[1], (u32)point[2], 0, 0, 0);
                }
                zr_2d_strip(frame, strip, 4);
            }
        }
    }
    return needsClipping;
}
