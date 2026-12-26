/* Scene renderer: models and texture sets from their twins, and draw items.
 *
 * The game's model library keeps its own logic and hands down draw items, one per block of
 * an entered model and pass. The renderer runs the vertex stage of the block's vertex
 * program family on the CPU, on the vertex arrays of the model twin: transform, clip flags,
 * perspective divide, the snap to sixteenths of a pixel, texture coordinates, fog and the
 * color of the lighting variant. It drops the triangles the original dropped and hands the
 * rest to the frame as screen-space triangles, through the path of the 2D interface.
 *
 * Before the transform the stage applies what the block's program applied: the blend of the
 * shape targets, and for the skinned families the weighted sum over the joints of a vertex.
 * After it, the face test of the passes that draw one side, and the extra strips of the
 * programs with a separate highlight or a reflection map.
 *
 * Matrices are 16 floats, rows first, with the translation in the last row: a point is a
 * row vector and is multiplied from the left (p' = p * M), as in the game's data.
 *
 * Threads. Models and texture sets are opened, bound, drawn and closed by the thread that
 * builds frames. Each function below states what else is allowed. */
#ifndef ZOHAR_ZR_SCENE_H
#define ZOHAR_ZR_SCENE_H

#include "zohar/zfs.h"
#include "zohar/zr.h"

ZOHAR_EXTERN_C_BEGIN

typedef struct ZrModel ZrModel;
typedef struct ZrTextureSet ZrTextureSet;

/* The vertex program families, by the model library's own numbers. */
enum {
    ZR_FAMILY_ENV = 1,     /* skinned blocks */
    ZR_FAMILY_PLAIN = 2,   /* ordinary blocks */
    ZR_FAMILY_PROREAL = 3, /* projected texture pass */
    ZR_FAMILY_ADD_ENV = 4, /* point lights, skinned blocks */
    ZR_FAMILY_ADD = 5,     /* point lights */
    ZR_FAMILY_TEX_ENV = 6, /* silhouette */
    ZR_FAMILY_DROP = 7,    /* drop shadow */
    ZR_FAMILY_COUNT = 8
};
/* The lighting variant of a block's program. */
enum {
    ZR_VARIANT_VERTEX_COLOR = 0, /* the color is the vertex color */
    ZR_VARIANT_LIGHT = 1,        /* three directional lights and ambient */
    ZR_VARIANT_SPECULAR = 2,
    ZR_VARIANT_SPECULAR_TWO_STRIPS = 3,
    ZR_VARIANT_REFLECTION = 4
};
/* Which sides of a block a pass draws. */
enum { ZR_SIDES_BOTH = 0, ZR_SIDES_FRONT = 1, ZR_SIDES_BACK = 2 };
/* Draw item flags. */
enum {
    ZR_ITEM_MATERIAL_COLOR = 1 << 0, /* material_color replaces the color of the twin's materials */
    ZR_ITEM_STATE_TEXTURE = 1 << 1,  /* the texture, filter, wrap and function of the state are used as given,
                                        with texture coordinates over the whole image */
    ZR_ITEM_NO_FOG_VALUE = 1 << 2,   /* vertices carry no fog (255) whatever the fog parameters say */
    ZR_ITEM_NORMALIZE = 1 << 3,      /* the skinned and the highlight programs scale normals back to length 1:
                                        the original's switch for parts and models with a scaled matrix */
    ZR_ITEM_MIRROR_Y = 1 << 4,       /* the mirror of a skinned model: in a skinned family (ENV / ADD_ENV),
                                        the y of every skinned vertex changes its sign regardless of sides */
    ZR_ITEM_FLAT_COLOR = 1 << 5,     /* every vertex takes flat_color as its color: no light, no vertex color */
    ZR_ITEM_NO_CONTACT_CAST = 1 << 6, /* its surface casts no contact shadow (a character's), though it
                                       * casts in the shadow maps and receives both */
    ZR_ITEM_NO_SSR = 1 << 7,          /* draws its reflection strip as original without feeding screen-space
                                       * reflections (e.g. stylized anime eye catchlights) */
    ZR_ITEM_KEEP_SLOPED = 1 << 8,     /* non-vertical triangles (world normal within ~63 deg of vertical,
                                       * e.g. sloped glass canopies and water) are kept beyond the original
                                       * guard band, while vertical walls/holograms stay subject to the guard */
    ZR_ITEM_HELD = 1 << 9             /* of a model that another holds (a weapon): the sphere given for its shadow
                                       * is its holder's, which it can reach out of (zr_scene_shadow_draw) */
};
/* The arrays a block has, as the twin states them. */
enum {
    ZR_ARRAY_NORMALS = 0x1,
    ZR_ARRAY_FLOAT_COLORS = 0x2,
    ZR_ARRAY_BYTE_COLORS = 0x4,
    ZR_ARRAY_BYTE_COLORS_SIGNED = 0x8,
    ZR_ARRAY_NORMAL_INDICES = 0x10,
    ZR_ARRAY_FACE_NORMALS = 0x20,
    ZR_ARRAY_SKIN = 0x40,
    ZR_ARRAY_MORPH = 0x80
};

#define ZR_IMAGE_NONE 0xFFFFFFFFu

/* ---- Assets ---- */

typedef struct ZrModelInfo {
    uint8_t key[16]; /* content key */
    char name[33];
    uint32_t block_count, run_count, material_count, vertex_count, part_count, joint_count;
    uint32_t flags;         /* 1: the original carries an embedded texture set */
    uint32_t binding_count; /* texture sets the converter resolved the materials against */
    float box_max[4], box_min[4], sphere[4];
} ZrModelInfo;

typedef struct ZrModelBlockInfo {
    char name[33], material_name[33];
    uint32_t first_run, run_count, vertex_count;
    uint32_t arrays;                              /* ZR_ARRAY_ bits */
    uint32_t family, point_light_family, variant; /* ZR_FAMILY_, ZR_VARIANT_ */
    uint32_t sides;                               /* 0 default, 1 front, 2 back, 3 back then front */
    uint32_t joint_mode;                          /* 0 none, 1, 2 or 4 joints per vertex */
    uint32_t flags, material_flags;               /* the original block's */
    int32_t part_id;
    uint32_t matrix_index_count;
    uint16_t matrix_indices[32]; /* 1-based indices into the model's matrices */
    float box_max[4], box_min[4], sphere[4];
    float uv_scroll[4], multiply_color[4]; /* as the file has them: the game changes its copy */
    uint32_t first_material;               /* the material of the block's first run */
} ZrModelBlockInfo;

typedef struct ZrModelMaterialInfo {
    uint32_t flags;
    uint32_t textured;        /* the material names a texture window */
    uint32_t alpha_test_hint; /* 1 when the texture's alpha takes part */
    float color[4], specular[4];
    float specular_exponent, alpha_scale;
    /* Of a twin of version 3, 0 otherwise: the material kind the vertex program chose its routine
     * by, and the material's blend register as the original's rasteriser took it (the four
     * selectors in the low byte, the fixed value in bits 32 to 39 are not kept). */
    uint32_t kind, blend;
    /* Also of version 3: the blend register of the material's second layer (its four selectors)
     * with the fixed value as the material states it, the material's value beside its flags, and
     * its window row (four factors the routines of the second layer take). second_textured is 1
     * when the second register set names a texture. */
    uint32_t blend_second;
    float blend_second_fix, value1;
    float window[4];
    uint32_t second_textured;
    /* Of a twin of version 4, 0 otherwise: the scroll of the texture coordinates, by the model's
     * table of 32 track values. Value k of the four (the first layer's u and v, the second layer's
     * u and v) is the table's value at scroll_slot[k] (0xFF: none, a value of 0) times
     * scroll_scale[k]; the original's program then took the v values with the opposite sign. */
    uint32_t scroll_slot[4];
    float scroll_scale[4];
    /* Of a twin of version 5, 0 and 0xFF otherwise: the distance fade of the material, a start and
     * a range in the model's units (see ZrMaterialProgram.distance_fade), and the place of a track
     * value in the model's table (as scroll_slot) that drives the opacity, 0xFF for none. */
    float fade_start, fade_range;
    uint32_t opacity_slot;
} ZrModelMaterialInfo;

/* Opens the model twin with this content key from the mounted packs. Null with a log line
 * when there is none or it is not a model twin of the version this code reads. The twin's
 * data stays referenced until zr_model_close. */
ZrModel *zr_model_open(ZrContext *c, ZfsSystem *fs, const uint8_t key[16]);
/* Opens the twin of a game path through its "twin:<path>" entry. */
ZrModel *zr_model_open_path(ZrContext *c, ZfsSystem *fs, const char *game_path);
/* Reads a twin from memory. The bytes are copied. For tools and tests. */
ZrModel *zr_model_open_memory(ZrContext *c, const void *twin, size_t size);
/* Frees the model. No frame under construction may still be given items that name it.
 * Frames already submitted do not refer to it. */
void zr_model_close(ZrModel *model);

/* Read-only queries. Safe from any thread while the model is open. */
void zr_model_info(const ZrModel *model, ZrModelInfo *out);
int zr_model_block(const ZrModel *model, uint32_t block, ZrModelBlockInfo *out);
int zr_model_material(const ZrModel *model, uint32_t material, ZrModelMaterialInfo *out);
/* Matrix by 0-based index into the file's table: the arrays A and B (part count each), then
 * C and D (joint count each). Null when out of range. */
const float *zr_model_matrix(const ZrModel *model, uint32_t index);
/* The content key of the texture set of binding i, and how the converter paired it
 * (0 none, 1 same name, 2 body, 3 embedded, 4 prefix). */
int zr_model_binding(const ZrModel *model, uint32_t binding, uint8_t key_out[16], uint32_t *pairing_out);
/* The joint data of a skinned block, vertex after vertex in the order of its runs: four
 * indices into the block's matrix index list (entry 0 is the block's part, 255 an unused
 * entry) and the four weights that go with them. Z_ERROR_RANGE for a bad block,
 * Z_ERROR_NOT_FOUND for a block without joints. The arrays live as long as the model. */
int zr_model_block_skin(const ZrModel *model, uint32_t block, const uint8_t **indices_out, const float **weights_out);

/* Opens a texture set twin by content key, by game path ("twin:<path>", and
 * "twin:<model path>#set" for the set embedded in a model) or from memory. */
ZrTextureSet *zr_texture_set_open(ZrContext *c, ZfsSystem *fs, const uint8_t key[16]);
ZrTextureSet *zr_texture_set_open_path(ZrContext *c, ZfsSystem *fs, const char *game_path);
ZrTextureSet *zr_texture_set_open_memory(ZrContext *c, const void *twin, size_t size);
/* The game path of the file (or member) the set's twin belongs to, by which its images are replaced
 * and dumped (<path>.edit\NN.png, zr_image_update_twin in zr.h). A set opened by path has it already; a
 * set opened by key gets it here from the code that knows which file it loaded, before its images
 * are first drawn. Null or empty: none, the images are neither replaced nor dumped. */
void zr_texture_set_set_path(ZrTextureSet *set, const char *game_path);
/* The set's game path, empty when it has none. Valid until the set is closed or given another. */
const char *zr_texture_set_path(const ZrTextureSet *set);
/* Frees the set and its images. The images are destroyed with the next submitted frame,
 * so frames that already drew them stay valid. No later item may name the set. */
void zr_texture_set_close(ZrTextureSet *set);
void zr_texture_set_key(const ZrTextureSet *set, uint8_t key_out[16]);
uint32_t zr_texture_set_image_count(const ZrTextureSet *set);
/* The image with this index, created and filled on first use. Null when out of range.
 * For the thread that builds frames. */
ZrImage *zr_texture_set_image(ZrTextureSet *set, uint32_t index);

/* Resolves the materials of a model for a texture set: through the twin's binding with the
 * set's content key, or, when the twin has none for it, by the window values of the
 * materials in the set's image list. The second case is reported once per pair in the log,
 * with the keys and the number of windows found.
 * Returns the number of material windows without an image (they draw untextured), or a
 * negative error. zr_scene_draw binds on first use, so calling this is only needed to
 * learn the result. */
int zr_model_bind(ZrModel *model, ZrTextureSet *set);

/* ---- Scene ---- */

/* The camera of a scene view, with its view and its projection apart. The view's clip matrix
 * stays the one the vertices go through: what the caller computed, in its own arithmetic. The
 * matrices are 4 x 4 for row vectors, a point p becomes p * m, as the clip matrix.
 *
 * id names the camera across frames: the caller gives one camera the same id in every frame, and
 * 0 means the view has no camera (a projection of its own, a layout). cut is the caller's count
 * of cuts: it changes when what the camera shows does not follow on from the frame before (a
 * jump, a switch of cameras, a new place or a new battle). The scene service compares a view's
 * camera with that of the same id in the frame before and treats it as cut also when the caller
 * did not say so but the camera turned or moved too far for one frame (zr_scene_view_continues). */
enum {
    ZR_VIEW_CAMERA_VALID = 1, /* the projection's fields below are known */
    /* The caller's own view rule ran for this camera: the scene draws exactly the blocks the
     * caller kept for it (zr_scene_cull_block), and its own test only checks them. */
    ZR_VIEW_CAMERA_CALLER_CULLS = 2,
    /* Every block is drawn, whatever its bounds: a debug view that shows what any camera leaves out. */
    ZR_VIEW_CAMERA_DRAW_ALL = 4
};
typedef struct ZrViewCamera {
    uint32_t id;
    uint32_t cut;
    uint32_t flags;      /* ZR_VIEW_CAMERA_ */
    float view[16];      /* world to camera space, where the camera looks along -z */
    float position[4];   /* the camera's position in the world */
    float tan_half_fov;  /* the tangent of half the vertical field of view */
    float aspect;        /* the projection's width over its height, the pixels' aspect included */
    float guard;         /* how many times wider and higher than the visible window the clip volume is */
    float guard_x;       /* how many times wider alone, where it differs from the height's; 0 for guard */
    float near_z, far_z; /* the distances of the near and the far planes */
    float jump_distance; /* a move of the camera this far or farther in one frame is a cut, 0 for no limit */
} ZrViewCamera;

/* The clip volume's width (axis 0) or height (axis 1) over that of the visible window. */
static inline float zr_view_guard(const ZrViewCamera *camera, int axis) {
    return axis == 0 && camera->guard_x > 0.0f ? camera->guard_x : camera->guard;
}

typedef struct ZrViewParams {
    float clip_matrix[16]; /* world to clip space: the camera's view matrix with its projection */
    ZrViewCamera camera;   /* the camera, view and projection apart */
    /* After the divide by w: x, y and z times the scale plus the offset give the original's
     * drawing coordinates (the area of 4096 units with the screen centred on 2048) and the
     * depth, 0 to 16777215 with larger values nearer. */
    float screen_scale[4], screen_offset[4];
    /* The drawing coordinate of the target's top left pixel: (1792, 1824) for the game's
     * 512 x 448 picture. */
    float draw_origin[2];
    float fog_color[4];  /* red, green, blue as 0 to 255 */
    float fog_params[4]; /* fog value = clamp(z + w * Q, x, y): 255 is no fog, 0 all fog */
    int16_t scissor[4];  /* x, y, width, height in pixels. A width of 0 leaves the items' own */
    /* The factor the original's vertex program put on the perspective term Q, which the level of a
     * mipmapped texture comes from (ZrGpuTextureLevels.q_scale), 0 for 1. */
    float texture_q_scale;
} ZrViewParams;

/* The inputs of the lighting, as the model library computes them per block. */
typedef struct ZrLightParams {
    float direction[3][4]; /* the three light directions in the part's own space */
    float color[3][4];     /* their colors, 1.0 full */
    float ambient[4];      /* lane w is the flat color of the DROP family */
    float camera[4];       /* the camera position in the part's space (highlights, face test) */
    /* Point lights of the families ADD and ADD_ENV: positions in the part's space. Each adds
     * its color times max(0, normal . offset) / |offset|^2 to the vertex color, where offset
     * runs from the vertex to the light, so the colors are on the scale of vertex colors
     * (128 is full intensity) at distance 1. With ZR_LIGHT_POINTS_BY_DISTANCE the weight is
     * 1 / |offset|^2 alone. */
    int point_count;
    float point_position[3][4], point_color[3][4];
    /* The light program (ZR_LIGHT_PROGRAM_). The second one, that of the model programs with six
     * directional lights and an ambient split in two:
     *   D = (sum over the six lights of max(0, n . Lk) Ck) + A h + A_lower (1 - h),
     *   h = (1 + n . split_axis) / 2,
     * and the vertex color is D c plus the point lights, which count in every family that has
     * them (point_count). The material color of the twin takes no part in D. */
    int program;
    float direction_more[3][4], color_more[3][4]; /* the lights 3 to 5, in the part's own space */
    float ambient_lower[4];
    float split_axis[4]; /* in the part's own space, length 1 */
    uint32_t flags;      /* ZR_LIGHT_ bits below */
} ZrLightParams;
/* The light programs. All run in either vertex stage, and all are lit per pixel in the lighting
 * mode ZR_LIGHTING_PIXEL: the second and the third from the item's own lights (the run's, with
 * material_lights) brought into the world, so that they need no light set of the scene.
 *
 * The third one, ZR_LIGHT_PROGRAM_FIELD, is the console's program of the field models (draw mode 3
 * of Episode II and Episode III, and the reflection kinds 8 and 11 of Episode III's mode 4). It
 * takes the lights 0 to 2 and the ambient A, no point lights and no material color, and chooses
 * its routine per material (ZrDrawItem.material_programs) as the second one does. Per vertex, with
 * c the vertex color, wk = max(0, n . Lk), Ck the light colors and
 *   D = ((C0 w0 + C1 w1) + C2 w2) + A,
 * m the camera direction mirrored about the normal, qk = max(0, m . Lk) squared the material's
 * number of times, S the routine's specular factor and
 *   H = ((C0 (c S)) q0 + (C1 (c S)) q1) + (C2 (c S)) q2,
 * the routines are, every lane held to 255 and cut:
 *   LIGHT            (((C0 c) w0 + (C1 c) w1) + (C2 c) w2) + A c
 *   HIGHLIGHT        H + min(D c, 255)
 *   HIGHLIGHT_STRIP  first strip D c. Second strip H with the first strip's alpha and the
 *                    coordinates of the second layer (as in the second program, without the fade
 *                    factor: fade_specular takes no part)
 *   ENVIRONMENT      first strip D c. Second strip the vertex color c with the unheld alpha below,
 *                    and the coordinates of the mirrored direction through the world matrix (as in
 *                    the second program)
 *   EMBOSS           the routine of the second program, from the lights 3 to 5, the lower ambient
 *                    and the split axis the record also carries
 * The alpha is c.w times the material alpha, held to 255 (not 128). The fade of the alpha by a
 * plane (ZrDrawItem.alpha_fade) comes after that product, in the console's order:
 *   (alpha (1 / l)) clamp(((a x + b y) + k z) + d - s, 0, l)
 * with k = c of the plane, except in the LIGHT routine, whose console loop reads the length l
 * there (a defect of the console's program, kept unless ZR_LIGHT_FIX_FADE_PLANE is set). */
enum { ZR_LIGHT_PROGRAM_THREE = 0, ZR_LIGHT_PROGRAM_SIX_SPLIT = 1, ZR_LIGHT_PROGRAM_FIELD = 2 };
/* ZrLightParams.flags. */
enum {
    /* ZR_LIGHT_PROGRAM_FIELD: the LIGHT routine's fade by a plane takes the plane's c for z, not the
     * length the console's loop read there. */
    ZR_LIGHT_FIX_FADE_PLANE = 1u << 0,
    /* The point lights weigh 1 / |offset|^2 alone, without max(0, normal . offset): the map program
     * of Episode III. Such point lights need no normal, so a block without normals has them too. */
    ZR_LIGHT_POINTS_BY_DISTANCE = 1u << 1
};

/* The routines of the program of six lights and the split ambient, chosen per material
 * (ZrDrawItem.material_programs). Terms as in ZR_LIGHT_PROGRAM_SIX_SPLIT, per vertex: c the vertex
 * color, U the lights 3 to 5 with the upper ambient times h, L the lights 0 to 2 with the lower
 * ambient times 1 - h, P the point lights, and with m the camera direction mirrored about the
 * normal (as in the highlight programs) H = (q0 C0 + q1 C1) + q2 C2, qk = max(0, m . Lk) squared
 * k + 1 times (the exponent of the material), over the lights 0 to 2. S is the routine's
 * specular factor (ZrMaterialProgram.specular). Every lane is clamped to 255 and cut, the alpha
 * is that of the lit routine.
 *   LIGHT            (U c + P) + L c
 *   HIGHLIGHT        ((H (c S)) + P) + min(L c + U c, 255)
 *   HIGHLIGHT_STRIP  first strip ((L c) + P) + U c. Second strip H (c S), with S times the
 *                    vertex's factor of alpha_fade (the distance term over the length, 1 without
 *                    it) when fade_specular is set, and the coordinates ((s + scroll2[0])
 *                    second_scale[0], (t + scroll2[1]) second_scale[1]) of the second layer's
 *                    scroll (ZrDrawItem.material_scroll, 0 without)
 *   ENVIRONMENT      first strip as HIGHLIGHT. Second strip the vertex color c with the alpha of
 *                    the first, and the coordinates ((e.x + 1) / 2 second_scale[0],
 *                    (e.y + 1) / 2 second_scale[1]) of e = m through the 3 x 3 part of the item's
 *                    world matrix (world_matrix, else part_matrix)
 *   NONE             the runs of the material are not drawn
 *   EMBOSS           three strips, one after the other, run by run, all drawn on both sides (no
 *                    face test) and with the vertex stage's colors (never lit per pixel). First
 *                    strip (H (c S)) + min(L c + U c, 255) with the alpha of the lit routine, no
 *                    point lights and no alpha_fade. Second strip the color 128 in every lane
 *                    with second_state, and the coordinates ((s + scroll[0]) + e.x) w[0],
 *                    ((t + scroll[1]) + e.y) w[1] of the first layer's scroll moved by the
 *                    emboss shift e (below), w = second_scale. Third strip the first strip's
 *                    color and coordinates (s + scroll[0], t + scroll[1]) with third_state,
 *                    both normalised over the image of the second register set (none without
 *                    second_textured). The shift e = (V0 L.x + V1 L.y) + V2 L.z, with V0 to V2 the
 *                    vertex's emboss vectors of the twin (version 7) and L light 0's direction
 *                    times emboss_scale, in the block's space as the twin stores them (also on
 *                    joints and shape blends). A block whose model has no emboss vectors takes
 *                    LIGHT, and so does a run of an item that is broken up (ZrDrawItem.break_up)
 *                    for its second and third strips.
 * The coordinates of a second strip are normalised over its image (the image of the material's
 * second register set when second_textured is set, none otherwise) and written times the vertex's
 * Q as the first strip's. The second strip goes over the first, run after run, with second_state
 * (its texture, filter, wrap and function are the renderer's: those of that image, or none), its
 * triangles those of the first. A material of a block without normals takes LIGHT.
 *
 * An item of the variant ZR_VARIANT_VERTEX_COLOR takes four of the routines, with g the multiply
 * color of the run and P the point lights of its lights:
 *   ENVIRONMENT      first strip min(c g, 255) without the point lights. Second strip
 *                    min(c g, 255) + P with the alpha of the first, and the coordinates of the
 *                    ENVIRONMENT routine above (m from the camera of the item's lights)
 *   NONE             the runs of the material are not drawn
 *   POINT_HIGHLIGHT  (c S) q in red, green and blue and c g in alpha, each held to 255, without the
 *                    point lights, with q = max(0, m . l) squared k + 1 times (the exponent of the
 *                    material), m as above (from the camera of the item's lights) and
 *                    l = (o - p) / |o - p| the direction from the vertex p to the point o
 *                    (ZrMaterialProgram.point, in the block's space)
 *   EMBOSS           the three strips of EMBOSS above, with the first and third strips'
 *                    color min(c + P, 255) in red, green and blue and c g in alpha (the multiply
 *                    color takes no part in red, green and blue), L light 0 of the item's lights
 * and the vertex colour program (c g + P) for every other value, and for ENVIRONMENT and
 * POINT_HIGHLIGHT on a block without normals. */
enum {
    ZR_MATERIAL_PROGRAM_LIGHT = 0,
    ZR_MATERIAL_PROGRAM_HIGHLIGHT = 1,
    ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP = 2,
    ZR_MATERIAL_PROGRAM_ENVIRONMENT = 3,
    ZR_MATERIAL_PROGRAM_NONE = 4,
    ZR_MATERIAL_PROGRAM_POINT_HIGHLIGHT = 5,
    ZR_MATERIAL_PROGRAM_EMBOSS = 6
};
typedef struct ZrMaterialProgram {
    uint32_t program; /* ZR_MATERIAL_PROGRAM_ */
    float specular[3];
    uint32_t fade_specular;
    float second_scale[2];
    uint32_t second_textured;
    ZrState second_state;
    /* The fade of the vertex alpha by the distance d from the camera to the vertex, in the block's
     * space: past a start s (when the whole part of d - s is above 0) the alpha is multiplied by
     * 1 - |d - s| / r, held at 0. A start and a range r; a range of 0 is no fade. */
    float distance_fade[2];
    float point[3]; /* the point of POINT_HIGHLIGHT, in the block's space */
    /* EMBOSS: the scale of the light direction in the shift (the material color's alpha in the
     * original), and the state of the third strip. */
    float emboss_scale;
    ZrState third_state;
    /* Nonzero when triangles of runs with this material are kept beyond the original guard band
     * regardless of orientation, bypassing the ground guard. */
    uint32_t keep_beyond;
} ZrMaterialProgram;

/* What the programs with a highlight or a reflection map take besides the lights. An item
 * without one uses a scale of 1, the reflection alpha of the material, a window over the
 * whole reflection texture and no rotation. */
typedef struct ZrHighlightParams {
    float scale;                   /* multiplies the highlight: the model's block alpha */
    float reflection_alpha;        /* the reflection strip's color is this times 128 in every lane */
    float reflection_window[4];    /* the block's window as the file has it: start and extent of u, then of v */
    float reflection_rotation[12]; /* three rows of four, applied to the reflection vector */
    /* The states of the second strips, or null for the item's state with these changes:
     * highlight strip: no texture, color times FIX 128 added to the picture, no depth write.
     * reflection strip: the reflection texture, blended by its alpha, no depth write. */
    const ZrState *highlight_state;
    const ZrState *reflection_state;
} ZrHighlightParams;

/* The projected texture of the PROREAL family, which draws a receiver again with a texture
 * projected onto it (the projected shadows).
 *
 * The texture is the item's state texture, used as given (as with ZR_ITEM_STATE_TEXTURE).
 * The texture coordinates of a vertex do not come from the twin: its position, after the
 * shape blend and the joints, goes through part_matrix and then through matrix into the
 * projector's space, and x and y of the result are fitted into the window:
 *   u = x * uv_window[1] + uv_window[0], v = y * uv_window[3] + uv_window[2]
 * with u and v normalised over the state's texture. The projector's matrix of the game is
 * affine, so no divide by its w is made. The clip test, the divide by the view's w and the
 * screen position are those of every family. There is no fog and no face test.
 *
 * The colors come from the variant: ZR_VARIANT_VERTEX_COLOR (the programs for the map layout)
 * or ZR_VARIANT_LIGHT (the programs for float layouts, rigid and skinned), with the lights the
 * item gives. The kind ZR_PROJECTION_HARD_STEP replaces the light by a step: the red, green
 * and blue of a vertex whose normal turns away from the first light direction (the direction
 * toward the projector that the game passes there) are 0, the others keep the vertex color.
 * Map blocks take the normal from the table by their index. The alpha is that of the
 * variant's program. */
enum { ZR_PROJECTION_SHADE = 0, ZR_PROJECTION_HARD_STEP = 1 };
typedef struct ZrProjectionParams {
    int kind;           /* ZR_PROJECTION_ */
    float matrix[16];   /* the world (after part_matrix) to the projector's space */
    float uv_window[4]; /* offset and scale of u, then of v */
} ZrProjectionParams;

/* The texture coordinates of a part that samples a copy of the picture (the screen-sampled parts
 * of the model library of Episode II, ZrDrawItem.screen_sample). The coordinates of a vertex do not
 * come from the twin but from a point near it on the screen. With p the position after the shape
 * blend and the joints, n its normal (after the normalisation the block asks for, 0 without
 * normals), c the camera of the item's lights (the origin without lights), d = p - c and
 * r = 1 / |d|, the point is
 *   e = ((n h) r + d r) + p,   h = ((c - p) . (n * -0.5)), summed as ((x + y) + z)
 * one unit further from the camera along the line of sight and half the normal's share of that
 * unit along the normal. e goes through the clip matrix, is divided by its own w and taken to the
 * drawing coordinates (X, Y) with the view's screen scale and offset, and
 *   u = X * uv_window[1] + uv_window[0], v = Y * uv_window[3] + uv_window[2]
 * normalised over the item's state texture (a capture of the picture, ZR_ITEM_STATE_TEXTURE). The
 * coordinates are interpolated with the perspective of the vertex itself. The clip test, the
 * divide, the screen position and the fog are those of every family. */
typedef struct ZrScreenSampleParams {
    float uv_window[4]; /* offset and scale of u, then of v, over the drawing coordinates */
} ZrScreenSampleParams;

typedef struct ZrFogParams {
    float color[4]; /* red, green, blue as 0 to 255. Lane w: the one fog value of a skinned model */
    float params[4];
} ZrFogParams;

/* What an item's draws are to the scene (ZrDrawItem.role). A renderer that builds something of
 * its own from the scene (shadows from casters, a structure for rays, data per pixel) takes each
 * surface once, from its main item, and leaves out what only stands for something else. */
enum {
    ZR_ROLE_MAIN = 0,          /* the block's surface as the picture shows it: its opaque or its alpha color pass */
    ZR_ROLE_DEPTH_PREPASS = 1, /* the same surface drawn into the depth before its color pass (alpha groups) */
    ZR_ROLE_REDRAW = 2,        /* a surface drawn again over itself: the receivers of a projected texture */
    ZR_ROLE_FAKE_SHADOW = 3,   /* a shadow made of geometry: a model flattened onto the ground */
    ZR_ROLE_AUX = 4,           /* drawn into an auxiliary target, not into the picture: the silhouette */
    ZR_ROLE_COUNT = 5
};

/* The routines of the break-up (ZrBreakUp.mode). */
enum {
    ZR_BREAK_UP_DRIFT = 1, /* the pieces turn, drift away from the centre in x and z and fall or rise */
    ZR_BREAK_UP_BURST = 2, /* the whole block bursts away from the centre once the centre is behind the plane */
    ZR_BREAK_UP_SWIRL = 3  /* the pieces swirl about the centre and rise */
};

/*
 * A block taken apart into its triangles: every triangle of every strip is drawn on its own, both
 * sides, and a triangle behind a plane is moved, turned and scaled as a loose piece. The vertices are
 * those after the shape blend and the joints, in the block's own space, where every value below is
 * given. With moves 0 the triangles are drawn where they are.
 *
 * Per triangle, with p0, p1 and p2 its corners, c = ((p0 k + p1 k) + p2 k) for k = 0x3eaaaaaa (a
 * third), d = (((a c.x + b c.y) + c c.z) + d) the plane's value at c (DRIFT and SWIRL) or at the centre
 * (BURST), and a triangle moves when d is not negative (its sign bit clear). With s = (d inverse_scale)
 * time and the triangle's number j (run_counts), the routines are:
 *   DRIFT: f = |sin(j + p0.x + p0.z)| 0.5 + 1. Each corner becomes R ((p - c) f) + c + o with o.x and
 *     o.z = h 0.5 / |h| s push for h = (c.x - centre.x, 0, c.z - centre.z), o.y = -(9.8 s s) sign.
 *   BURST: g = |sin(j + p0.x + p0.z)|, f = g 2 + 1. Each corner becomes R ((p - c) f) + o with
 *     o = ((c - centre) / |c - centre| s) (((g 5) + 1) 2) push + c, and o.y less 4.9 s s push.
 *   SWIRL: with u = d time, a = (s s) 4 + s 3 and k = (s 5) push + 1, each corner becomes
 *     R (p - c) + o with o the point (c.x - centre.x, c.y, c.z - centre.z) turned by a about y and
 *     scaled by k in x and z, then o.y plus u u push, o.x and o.z plus centre.x and centre.z.
 * R is rotation, a row vector convention (p.x row 0 + p.y row 1 + p.z row 2), and it turns the normals
 * too. sin is the original's odd polynomial to the ninth power after the reduction by pi.
 *
 * The colours are the break-up's own: ((C0 w0 + C1 w1) + C2 w2 + ambient) times the vertex colour,
 * held to 255, from the first three lights of the item's lights (wk = max(0, n . Lk)), and the vertex
 * alpha times the run's material alpha, held to 255. The point lights, the other three lights and
 * the material colour take no part. A run whose material routine (ZrMaterialProgram) is
 * ENVIRONMENT has a second strip of half the vertex colour with the coordinates of the mirrored camera
 * direction, and one whose routine is HIGHLIGHT_STRIP a second strip of the highlight times the
 * specular colour times the vertex colour, with the coordinates of the first layer's scroll in the
 * second layer's scale. Other routines are the lit one.
 */
typedef struct ZrBreakUp {
    uint32_t mode;  /* ZR_BREAK_UP_ */
    uint32_t moves; /* nonzero: the triangles behind the plane move */
    float plane[4]; /* a, b, c and d */
    float rotation[3][4]; /* rows, lane w unused */
    float centre[4];      /* x, y and z, lane w unused */
    float time;
    float sign; /* 1, or -1 for pieces that rise (DRIFT) */
    float inverse_scale;
    float push;
    /* By run of the block: the number of the run's first triangle, and the next triangles of the run
     * take one less each (the original counted the triangles of a batch down to 2). Null: 0 for every
     * run. */
    const int32_t *run_counts;
} ZrBreakUp;

/* One block of an entered model in one pass. */
typedef struct ZrDrawItem {
    /* Names the block's geometry across frames: the caller gives the same block of the same
     * object the same key in every frame it draws it, whatever else enters, leaves or is
     * culled. Several items of one block (its passes, its programs, its viewports) share it.
     * The caller builds it from who entered the model (zr_draw_item_default sets the block
     * index alone). The renderer keeps it in the item's record. */
    uint64_t key;
    ZrModel *model;            /* the twin of the entered model */
    ZrTextureSet *texture_set; /* the set bound at entry, or null: untextured */
    uint16_t block;
    uint16_t family, variant; /* ZR_FAMILY_, ZR_VARIANT_ */
    uint16_t pass;            /* the model library's pass number, for the inspector */
    uint16_t sides;           /* ZR_SIDES_ */
    uint16_t flags;           /* ZR_ITEM_ */
    /* Blend, tests, mask and fog switch of the pass. Unless ZR_ITEM_STATE_TEXTURE is set,
     * the texture, filter, wrap, texture function and texture alpha come from the material
     * of each run. With the fog switch on, the fog color comes from fog or from the view. */
    ZrState state;
    const float *part_matrix; /* the block's space to the world, 4 x 4. Null for identity */
    /* The matrices of the block's matrix index list, 4 x 4 each, in the order of the list:
     * entry 0 is the part's, the others are the skin matrices of the joints. A vertex of a
     * skinned family is the sum over its joints of weight times (vertex * matrix), and the
     * result is then taken through part_matrix and the view like any other vertex. Only the
     * first three lanes of each row are read, so the values the game keeps in lane w do
     * not matter. A skinned block without them is drawn with part_matrix alone. */
    const float *bone_matrices;
    int bone_count;
    const ZrLightParams *lights; /* null: no directional light and an ambient of 1.0 */
    const ZrFogParams *fog;      /* null: the view's */
    float material_color[4];     /* used with ZR_ITEM_MATERIAL_COLOR */
    uint32_t flat_color;         /* used with ZR_ITEM_FLAT_COLOR: red in the low byte, on the original scale */
    float multiply_color[4];
    float uv_scroll[2];
    float shape_weight;
    float transparency; /* multiplies the material's alpha scale */
    const ZrProjectionParams *projection; /* for the PROREAL family, which is not drawn without */
    const ZrHighlightParams *highlight; /* for the variants above ZR_VARIANT_LIGHT, or null */
    uint8_t role;                       /* ZR_ROLE_ */
    /* The block's space to the world where part_matrix is not that: a pass that changes the
     * geometry on its way to the picture (the flattening of the drop shadow) gives part_matrix with
     * the change and this without it. Null: part_matrix is the world matrix. The vertices drawn
     * go through part_matrix alone. */
    const float *world_matrix;
    /* The number of the frame's light set (zr_scene_add_light_set) whose lights in the world are
     * the lights the item's programs take in its own space, 0 for none: an item whose programs
     * take no light, or lights that are no set of the scene (a projector's). */
    uint32_t light_set;
    /* The object the item belongs to, for the scene's own shadows (zr_scene_shadow_begin): an
     * object casts no shadow on itself. 0 for none (the map). */
    uint32_t owner;
    /* The state of the runs of each material of the twin, by the twin's material index, for a
     * program that chose blend, tests, depth write and fog per material: a run whose material
     * is below material_count takes its state from here in place of state (its texture,
     * filter, wrap and function still come from the material unless ZR_ITEM_STATE_TEXTURE is set,
     * and the scissor and the fog color as for state). Null: every run takes state. The vertices
     * carry fog values when state has fog on. Read during zr_scene_draw only. */
    const ZrState *material_states;
    /* For an item whose lights use ZR_LIGHT_PROGRAM_SIX_SPLIT or ZR_LIGHT_PROGRAM_FIELD: the lights
     * of the runs of each material in place of lights, by the same index, or null (an entry null:
     * lights). An entry may name the other of these two programs: the run is then drawn by it (the
     * reflection kinds of Episode III's mode 4 take the field program inside an item of the second
     * program). The camera position stays that of lights. */
    const ZrLightParams *const *material_lights;
    uint32_t material_count; /* entries of material_states, material_lights, material_multiply, material_programs and material_scroll */
    /* The multiply color of the runs of each material in place of multiply_color, 4 floats per
     * material by the twin's material index, or null. */
    const float *material_multiply;
    /* For an item whose lights use ZR_LIGHT_PROGRAM_SIX_SPLIT or ZR_LIGHT_PROGRAM_FIELD and whose
     * variant is ZR_VARIANT_LIGHT, and for an item of the variant ZR_VARIANT_VERTEX_COLOR: the routine of the runs of each
     * material (ZrMaterialProgram), by the same index, or null for the item's routine everywhere. */
    const ZrMaterialProgram *material_programs;
    /* The scroll of the texture coordinates of the runs of each material, 4 floats per material by
     * the same index, or null: the first layer's s and t in place of uv_scroll, then the second
     * layer's (the second strip of HIGHLIGHT_STRIP). */
    const float *material_scroll;
    /* The fade of the vertex alpha by the distance from a plane, or null: 7 floats, the plane's a, b,
     * c and d, the start s, the length l and 1 / l. Before the program, the alpha c of each vertex at p
     * (after the shape blend and the joints) becomes (c (1 / l)) clamp(((a x + b y) + c z) + d - s,
     * 0, l): 0 up to the start, the alpha itself from the start plus the length on. */
    const float *alpha_fade;
    /* Two planes that drop vertices, or null: 8 floats, a, b, c and d of the first plane, then of
     * the second. A vertex whose position (after the shape blend and the joints) through the world
     * matrix (world_matrix, else part_matrix) is w is kept while (((a w.x + b w.y) + c w.z) - 0.01)
     * + d of the first plane and ((a w.x + b w.y) + c w.z) + d of the second are both below 0; the
     * triangle that ends at a vertex that is not kept is not drawn (it counts with the face test's). */
    const float *plane_drop;
    /* A direction and a centre that drop vertices, or null: 8 floats, x, y and z of the direction, an
     * unused lane, then x, y and z of the centre and an unused lane, all in the block's own space. A
     * vertex at p (after the shape blend and the joints) with the normal n (the block's normal, or
     * the table's by its index for a block without normals) is kept while ((n.x d.x + n.y d.y) + n.z
     * d.z) and (((c.x - p.x) n.x + (c.y - p.y) n.y) + (c.z - p.z) n.z) are both 0 or more; the
     * triangle that ends at a vertex that is not kept is not drawn. A vertex without a normal is kept. */
    const float *facing_drop;
    /* The block taken apart into its triangles (ZrBreakUp), or null. Such an item is drawn by the
     * vertex stage on the processor and lit per vertex, and the shape of its pieces has no motion of
     * the frame before. Read during zr_scene_draw only. */
    const ZrBreakUp *break_up;
    /* The coordinates of a copy of the picture (ZrScreenSampleParams) in place of the twin's, or
     * null. Not in the PROREAL family, whose coordinates come from its projector. */
    const ZrScreenSampleParams *screen_sample;
} ZrDrawItem;

/* The lights of a light set as the caller keeps them in the world, before it brings them into
 * the space of each block it draws with them (ZrLightParams). For readers of the frame's scene:
 * the vertex stage does not read them. */
typedef struct ZrSceneLightSet {
    float direction[3][4]; /* from a surface toward each directional light, lane w 0 */
    float color[3][4];     /* their colors, 1.0 full */
    float ambient[4];      /* red, green and blue, lane w 0 */
    int point_count;       /* point lights, 0 to 3 */
    float point_position[3][4];
    float point_color[3][4]; /* as ZrLightParams.point_color: 128 is full intensity at distance 1 */
    /* The directional light whose direction the caller's own shadows follow, -1 for none. */
    int key_light;
} ZrSceneLightSet;

/* Fills an item for a block with what the twin states: family, variant, multiply color and
 * UV scroll of the file, a transparency of 1, the default state and no matrices or lights. */
void zr_draw_item_default(ZrDrawItem *item, ZrModel *model, ZrTextureSet *set, uint32_t block);

/* ---- Which blocks a view draws ----
 *
 * The caller hands every block of the scene to the view's test, also the blocks its own view
 * rule leaves out for its own camera, with the reasons that rule gave. The scene decides per view
 * (zr_scene_cull_block): for the camera the caller's rule ran for it keeps exactly the blocks the
 * caller kept, so that the picture is the caller's, and for any other camera it tests the block's
 * bounds against that camera's view. A block a view does not draw costs the test alone. */
enum {
    ZR_CULL_MODEL = 1u << 0,    /* the bounds of the whole model lie outside the camera's view */
    ZR_CULL_BOUNDS = 1u << 1,   /* the block's own bounds lie outside */
    ZR_CULL_JOINTS = 1u << 2,   /* every joint of a skinned block lies outside */
    ZR_CULL_OCCLUDED = 1u << 3, /* behind one of the caller's occlusion volumes, valid for its camera alone */
    ZR_CULL_WINDOW = 1u << 4,   /* outside this view's window, where the caller draws several windows */
    ZR_CULL_REASON_COUNT = 5,
    ZR_CULL_REASONS = (1u << ZR_CULL_REASON_COUNT) - 1,
    ZR_CULL_TESTED = 1u << 8 /* the caller tested the block's own bounds: kept unless a reason is set */
};
typedef struct ZrCullBlock {
    float sphere[4]; /* a sphere around the block in the world: centre and radius */
    uint32_t caller; /* ZR_CULL_ bits of the caller's rule for its camera */
} ZrCullBlock;

/* Where an item's vertex stage ran (ZrSceneItemRecord.stage, ZrSceneStats.items_by_stage): on
 * the processor because the frame's stage is the processor's, on the card, or on the processor
 * although the card was asked, by the rule that kept it there. */
enum {
    ZR_ITEM_STAGE_PROCESSOR = 0,
    ZR_ITEM_STAGE_CARD = 1,
    ZR_ITEM_STAGE_WIDE = 2,   /* its block has wide normals or wide shape targets (console arithmetic) */
    ZR_ITEM_STAGE_JOINTS = 3, /* its block names a joint beyond the item's matrices */
    ZR_ITEM_STAGE_ROOM = 4,   /* the card's model arena or the frame's vertex limit had no room */
    ZR_ITEM_STAGE_COUNT = 5
};

/* Counters of the scene work done for a frame so far. */
typedef struct ZrSceneStats {
    uint32_t views;
    uint32_t items;              /* items given to zr_scene_draw */
    uint32_t items_skipped;      /* items of a family that is not drawn, or with a bad block */
    uint32_t runs;               /* strips processed */
    uint32_t vertices_in;        /* vertices through the vertex stage */
    uint32_t triangles_in;       /* triangles the strips hold */
    uint32_t triangles_out;      /* triangles handed to the rasteriser */
    uint32_t triangles_rejected; /* triangles dropped by the clip rule */
    uint32_t draws;              /* state changes handed to the frame */
    uint32_t untextured_runs;    /* runs of a textured material whose window has no image */
    uint64_t cpu_microseconds;   /* time spent inside zr_scene_draw */
    uint32_t items_by_family[ZR_FAMILY_COUNT];
    uint32_t vertices_skinned;  /* vertices through the weighted sum over joints */
    uint32_t vertices_blended;  /* vertices through the shape blend */
    uint32_t triangles_culled;  /* triangles dropped by the face test */
    uint32_t highlight_strips;  /* second strips with the highlight alone */
    uint32_t reflection_strips; /* second strips with the reflection map */
    uint32_t second_layers;     /* of the second strips, those drawn as the second layer of their run's draw */
    uint32_t runs_above_one;    /* runs of card items kept on the processor: their blend can take factors above 1.0 */
    uint32_t items_prepared;    /* items whose set-up was made, not taken from the one kept for their block */
    /* The stage on the graphics card (zr_scene_set_vertex_stage). Of vertices_in, the vertices
     * and strips whose stage the card ran, and the triangles they hold. The card decides which of
     * them are kept and sends its counts back a frame or two later: zr_scene_stats leaves them
     * out of triangles_out, _rejected and _culled, zr_scene_last_stats has them (after
     * zr_scene_settle, for the last frame too). In the comparison the processor's counters are
     * whole and these count the work the card did beside it. */
    uint32_t vertices_card, runs_card, items_card, triangles_card;
    uint32_t blocks_on_card;      /* blocks that went to the card with this frame */
    uint32_t blocks_refused;      /* blocks kept on the processor with this frame (wide normals, no room) */
    uint64_t card_upload_bytes;   /* model arrays copied for the card with this frame */
    uint64_t card_array_bytes;    /* the model arrays held for the card, at the end of the frame */
    uint64_t card_param_bytes;    /* the parameter tables of the frame, in bytes */
    uint32_t items_by_stage[ZR_ITEM_STAGE_COUNT]; /* items drawn, by where their stage ran */
    /* What the caller's own view rule found outside every view of its camera, as it reported with
     * zr_scene_note_culled: whole models, and single blocks of models it drew. */
    uint32_t models_culled_by_caller, blocks_culled_by_caller;
    /* Items dropped inside zr_scene_draw because their conservative bounding volume lies outside
     * the view's frustum (also counted in items_skipped). */
    uint32_t items_culled;
    /* 2D draws into the game target that write depth after the frame's first scene draw there.
     * Depth read after such a draw is not the scene's alone. */
    uint32_t depth_writes_after_scene;
    /* Views with a camera that does not follow on from the frame before
     * (zr_scene_view_continues), and of them those the caller did not count as a cut. */
    uint32_t camera_cuts, camera_cuts_detected;
    /* Items by where the positions of their vertices in the frame before came from (the motion
     * output): their own inputs of the frame before, this frame's inputs seen from where the
     * camera was (an item the frame before did not have), or none (a camera that does not follow
     * on, a view without a camera, the silhouette). Of the first two, the items whose vertices
     * did not move. */
    uint32_t items_matched, items_camera_only, items_without_previous, items_still;
    /* Blocks given to zr_scene_cull_block, and of them those not drawn in their view. */
    uint32_t blocks_given, blocks_hidden;
    /* For views whose camera the caller culled for (ZR_VIEW_CAMERA_CALLER_CULLS), where the scene's
     * own test of the same block against the same camera disagrees with the caller: blocks the
     * caller left out that the test keeps, by the caller's first reason (ZR_CULL_ bit index), and
     * blocks the caller kept that the test leaves out, those it tested itself and the others. */
    uint32_t cull_kept_by_test[ZR_CULL_REASON_COUNT];
    uint32_t cull_left_by_test_tested, cull_left_by_test_untested;
} ZrSceneStats;

/* Starts a view. The parameters are copied. One view is open at a time per frame. */
void zr_scene_begin_view(ZrFrame *f, const ZrViewParams *view);
/* 1 when the open view's camera follows on from the view of the same camera id in the frame
 * before, 0 when it does not or the view has no camera: that frame had no such camera, frames
 * without one came between, the caller's cut count changed, or the camera turned by more than
 * 60 degrees, moved its jump distance or farther, or changed its field of view by a quarter or
 * more. What a renderer keeps of the picture from frame to frame is valid only while it does. */
int zr_scene_view_continues(ZrFrame *f);
/* Draws items in the order given. The vertex stage runs inside the call, on the calling
 * thread, so everything the items point to only has to stay valid until it returns. The
 * thread must be in the float mode of zrt_float_mode_enter: the call asserts it. */
void zr_scene_draw(ZrFrame *f, const ZrDrawItem *items, int count);
void zr_scene_end_view(ZrFrame *f);
/* The counters of the frame, for the render inspector. Call before the frame is submitted. */
void zr_scene_stats(ZrFrame *f, ZrSceneStats *out);
/* Adds to the frame's counters the models and blocks the caller's own view rule found outside
 * the view of its camera. Only counted: what is drawn is decided by zr_scene_cull_block. */
void zr_scene_note_culled(ZrFrame *f, uint32_t models, uint32_t blocks);
/* Enters a light set into the frame's table and returns its number for ZrDrawItem.light_set: 1
 * for the first set of the frame, the number of an equal set entered before, 0 when the table
 * holds ZR_SCENE_LIGHT_SET_LIMIT sets already. The set is copied. */
#define ZR_SCENE_LIGHT_SET_LIMIT 256
uint32_t zr_scene_add_light_set(ZrFrame *f, const ZrSceneLightSet *set);
/* 1 when the view of this camera draws the block, 0 when it does not. The camera is the one the
 * view is or will be opened with (ZrViewParams.camera). With ZR_VIEW_CAMERA_DRAW_ALL every block
 * is drawn. With ZR_VIEW_CAMERA_CALLER_CULLS a block is drawn exactly when the caller gave no
 * reason against it, and the scene's own test runs beside the caller's for the statistics.
 * Otherwise the sphere is tested against the camera's visible frustum (zr_scene_sphere_in_view),
 * and a camera without a known projection draws every block. Counted in the frame's statistics.
 * For the thread that builds the frame. */
int zr_scene_cull_block(ZrFrame *f, const ZrViewCamera *camera, const ZrCullBlock *block);
/* Whether a sphere (world centre and radius) reaches into the visible part of a camera's view: the
 * frustum around the camera's -z axis with the half extents tan_half_fov * aspect across and
 * tan_half_fov up per unit of depth, between near_z and far_z. The guard band is not part of it.
 * A sphere that touches a plane counts as outside, as in the original's test. 1 for a camera
 * without ZR_VIEW_CAMERA_VALID. Any thread. */
int zr_scene_sphere_in_view(const ZrViewCamera *camera, const float sphere[4]);

/* ---- Where the vertex stage runs ----
 *
 * By default the processor runs the stage, inside zr_scene_draw. The graphics card can run it
 * instead, for every program of every family with the joints and the shape blend: the block's
 * arrays go to the card once, when an item first draws it on the card, each frame sends the
 * parameters of its views, items and runs, and the card computes the vertices and the triangles
 * kept in two compute passes before the frame is drawn. A block with wide normals stays on the
 * processor (decided once per block), and so do an item whose block names a joint beyond the
 * item's matrices and the runs the card has no room for (ZR_ITEM_STAGE_). */
enum {
    ZR_VERTEX_STAGE_PRECISE = 0,   /* the processor: the reference */
    ZR_VERTEX_STAGE_FAST = 1,      /* the card with integer arithmetic: the processor's results bit for bit */
    ZR_VERTEX_STAGE_VERY_FAST = 2, /* the card with its own floats: results close to the processor's */
    ZR_VERTEX_STAGE_COMPARE = 3,   /* for developers: the processor's results are drawn, the card's compared */
    ZR_VERTEX_STAGE_COUNT = 4
};
/* Chooses where the stage runs from the next frame on, and returns the stage in use. The card
 * is tried once per context, at the first request for it: the passes are built and a small
 * known input goes through the integer passes and is compared with the processor's stage. When
 * the device has no compute or the test fails, every request gives ZR_VERTEX_STAGE_PRECISE for
 * the context's life, with one log line. compare_native: the comparison computes and compares
 * the native variant too. For the thread that builds frames, with no frame submitted from
 * another thread meanwhile: the first request waits for the submitted frames and uses the
 * device. */
int zr_scene_set_vertex_stage(ZrContext *c, int stage, int compare_native);
/* The stage in use. */
int zr_scene_vertex_stage(ZrContext *c);
/* 1 when the card passed its test, -1 when it cannot run the stage, 0 before it was tried. */
int zr_scene_vertex_stage_card(ZrContext *c);

/* ---- Where the lighting is evaluated ----
 *
 * By default the vertex stage lights each vertex and the picture interpolates its colors, as the
 * original did: the reference. Per-pixel lighting evaluates the same programs for each pixel
 * instead, from the interpolated normal brought to length 1, the world position and the item's light
 * set (zr_gpu.h, ZrGpuLighting). It takes over the light of the lit programs (ZR_VARIANT_LIGHT and
 * above, with their point lights and the highlight strip of the two-strip program) of the families
 * ENV, PLAIN, ADD and ADD_ENV, for blocks with normals and items whose light_set names a set of the
 * frame or whose lights use ZR_LIGHT_PROGRAM_SIX_SPLIT, which are lit from their own lights (each
 * run's, with material_lights) brought into the world. Every other draw keeps the light of its vertices: the vertex color programs, blocks without
 * normals or with normals from the table, the projected texture, the silhouette, the drop shadow,
 * flat colors, signed byte colors, a run with wide normals, and the reflection strip, whose
 * coordinates stay those of its vertices. The vertices, their alpha and every test are those of
 * the vertex stage in both modes. */
enum { ZR_LIGHTING_VERTEX = 0, ZR_LIGHTING_PIXEL = 1, ZR_LIGHTING_COUNT = 2 };
/* Chooses where the lighting is evaluated from the next frame on, and returns the mode in use:
 * ZR_LIGHTING_VERTEX where the device cannot light per pixel (zr_gpu_lighting_supported). The first request for per-pixel lighting waits for the submitted frames and
 * uses the device. For the thread that builds frames. */
int zr_scene_set_lighting(ZrContext *c, int mode);
/* The mode in use. */
int zr_scene_lighting(ZrContext *c);

/* ---- Texture levels and anisotropy (video.mipmaps, video.anisotropy) ----
 *
 * ZR_MIPMAPS_ORIGINAL with anisotropy 1: the scene's textures have the levels the game stored and
 * draw them as the game's materials ask, with the level the original's rasteriser chose
 * (ZrGpuTextureLevels); the others have none. The scenery is the map's own surfaces (the items of
 * no object, ZrDrawItem.owner 0, as themselves or in their depth pass) that the scene draws with
 * linear filtering. ZR_MIPMAPS_SCENERY, or an anisotropy above 1, draws the scenery with the card's
 * own level (ZR_GPU_LEVELS_CARD): level 0 exactly as the original samples it wherever the texture
 * is drawn at more than half its size, smaller levels where it is drawn smaller, which follows the
 * internal resolution. A material with the game's levels (Episode II's ground, roads and walls)
 * takes the card's choice of them in place of the original's, which chose by distance alone.
 * ZR_MIPMAPS_SCENERY also gives levels made by zr_texture_levels_generate, at their first draw, to
 * the scenery textures without levels of the game's. Anisotropy (1 none, 2, 4, 8 or 16): the
 * scenery draws take that many samples along the direction a surface recedes in, where the texture
 * is drawn at less than half its size, from whatever levels it has (without the game's or made
 * ones, its single level). Everything else is drawn as the original: the characters, their
 * equipment and the objects, the projected textures and the draws with nearest filtering, the 2D
 * draws, the effects, the captures of the picture and the images written while the game runs.
 * Both apply at the next frame. */
enum { ZR_MIPMAPS_ORIGINAL = 0, ZR_MIPMAPS_SCENERY = 1, ZR_MIPMAPS_COUNT = 2 };
void zr_scene_set_mipmaps(ZrContext *c, int mode);
int zr_scene_mipmaps(ZrContext *c);
void zr_scene_set_anisotropy(ZrContext *c, int samples);
int zr_scene_anisotropy(ZrContext *c);
/* The number of levels of a picture's full chain, down to one texel. */
int zr_texture_levels_count(int width, int height);
/* The bytes of a picture's pixels with levels levels. */
size_t zr_texture_levels_bytes(int width, int height, int levels);
/* Writes into out (zr_texture_levels_bytes of the full chain) the picture rgba (red, green, blue,
 * alpha on the original's scale) and its smaller levels down to one texel, and returns how many
 * levels that is. Each texel of a level averages the 2 x 2 texels of the level above (3 at the last
 * texel along an odd side), in linear light, weighted by their alpha so that the color of clear texels
 * does not bleed in. A cut-out picture (nine texels in ten clear or opaque) has the alpha of each
 * level scaled so that as many texels pass an alpha test at alpha_reference as in the picture itself
 * (0: none kept), never above the picture's highest alpha. */
int zr_texture_levels_generate(const uint8_t *rgba, int width, int height, int alpha_reference, uint8_t *out);

/* ---- Shadows ----
 *
 * By default the scene has the shadows the caller draws itself (the reference). ZR_SHADOWS_DYNAMIC
 * draws shadow maps of the key light instead: the depth of the casters seen from the light, in
 * ZR_SHADOW_CASCADES cascades that cover the view of a camera from near to far at growing scales,
 * each fitted around its part of the view and moved in whole texels so that its edges stay still
 * while the camera moves. A caller that switches it on leaves its own shadows out
 * (zr_scene_shadows says whether the frames it builds have them).
 *
 * Per frame the caller opens the shadow pass with the camera of its main view and its light set
 * (zr_scene_shadow_begin), hands the blocks that cast and that the light's volume reaches, whatever
 * its own view rule decided (zr_scene_shadow_cull, zr_scene_shadow_draw), and closes it, before it
 * draws the views. The caller chooses the casters. A block lit by its vertex
 * colors (the painted light of the map layout) never casts: its paint holds its own shadows. A
 * caster casts when it is opaque or cut by an alpha test, which then reads its texture.
 *
 * The shadow falls along the direction the caller's own shadows follow (or the key light's), at
 * most 60 degrees from vertical. Where that falls straight down it leans 20 degrees from vertical,
 * away from the first other light of the set that shines across the ground, or else away from a
 * fixed direction of the world.
 *
 * Receivers are the main items of the four families that draw the picture that are not added to it.
 * At every pixel the shadow multiplies the finished color (after the light, the texture and the fog)
 * by 1 - d, with d one darkness for every shadow, 45 / 128 times the strength
 * (zr_scene_set_shadow_strength), at most 1, in both lighting modes and on every receiver alike: the
 * map with its painted light, characters and objects. A caster casts nothing on its own object
 * (ZrDrawItem.owner, the same and not 0: hair on a face, an arm on the body). Along one line toward
 * the light the map holds the caster nearest to the light. The edges are softened over a width in the
 * world that the softness scales (zr_scene_set_shadow_softness). Where the device cannot draw shadow
 * maps the mode stays ZR_SHADOWS_ORIGINAL.
 *
 * The dynamic shadows include contact shadows (zr_contact.h of the render services): the small
 * shadows of the key light that the maps miss where a caster touches or nearly touches what it stands
 * on or against (feet on the ground, a prop on a table, a chin over the neck, a character against a
 * wall), found by a short ray from each pixel's surface toward the light over the depth of the
 * picture, after the frame's last scene draw that writes depth (the point of the occlusion). They take
 * the maps' darkness, the strength included, and where a pixel is in the map's shadow already the
 * larger of the two is taken. The id output is asked for while the mode is dynamic. */
enum { ZR_SHADOWS_ORIGINAL = 0, ZR_SHADOWS_DYNAMIC = 1, ZR_SHADOWS_COUNT = 2 };
#define ZR_SHADOW_CASCADES 3
/* Chooses the shadows from the next frame on and returns the mode in use. For the thread that
 * builds frames: the first request for dynamic shadows waits for the submitted frames and uses the
 * device. */
int zr_scene_set_shadows(ZrContext *c, int mode);
int zr_scene_shadows(ZrContext *c);
/* The shadow map's texels along a side, 512 to 4096 (2048 by default), the scale of the shadows'
 * darkness, 0 to 2 (1 by default), and the width of the soft edges, 0 (hard) to 2 (1 by default). */
void zr_scene_set_shadow_size(ZrContext *c, int size);
void zr_scene_set_shadow_strength(ZrContext *c, float strength);
void zr_scene_set_shadow_softness(ZrContext *c, float softness);
/* The size of the game's world against the shadows' distances, 1 by default (0.0625 to 64): the
 * cascades reach 24 times it from the camera, and a caster may stand 400 times it toward the light
 * in front of its cascade. For a game whose characters stand farther from its cameras in its own units. */
void zr_scene_set_shadow_scale(ZrContext *c, float scale);
/* Opens the frame's shadow pass for the view of a camera, with the light set light_set of the
 * frame (zr_scene_add_light_set) and the direction the caller's own shadows fall along (from a
 * surface toward the light, or null for the key light's). Returns 1 when shadows are drawn, 0 when
 * the mode is the original or there is no camera or key light. */
int zr_scene_shadow_begin(ZrFrame *f, const ZrViewCamera *camera, uint32_t light_set, const float direction[3]);
/* The cascades a block's sphere reaches, one bit each, 0 for none or outside an open pass. */
int zr_scene_shadow_cull(ZrFrame *f, const ZrCullBlock *block);
/* Draws an item into the cascades its block's sphere (centre and radius in the world) reaches. The
 * item is the block's main item, as the caller would draw it. Everything it names only has to stay
 * valid until the call returns. */
void zr_scene_shadow_draw(ZrFrame *f, const ZrDrawItem *item, const float sphere[4]);
/* Closes the shadow pass: the draws of the views after it receive its shadows. */
void zr_scene_shadow_end(ZrFrame *f);

/* Output fields of the comparison. x and y in sixteenths of a pixel, z in depth units, q in units
 * in the last place, s and t in 1/65536 of the texture (rounded up), the color lanes and the fog
 * in levels of 255, the clip flag. XY
 * counts the vertices whose x or y differ (off the processor's 1/16 grid). */
enum {
    ZR_VSTAGE_X,
    ZR_VSTAGE_Y,
    ZR_VSTAGE_XY,
    ZR_VSTAGE_Z,
    ZR_VSTAGE_Q,
    ZR_VSTAGE_S,
    ZR_VSTAGE_T,
    ZR_VSTAGE_R,
    ZR_VSTAGE_G,
    ZR_VSTAGE_B,
    ZR_VSTAGE_A,
    ZR_VSTAGE_FOG,
    ZR_VSTAGE_CLIP,
    ZR_VSTAGE_FIELDS
};
typedef struct ZrVertexStageDiff {
    uint64_t vertices;                    /* compared */
    uint64_t differ;                      /* with any output word different */
    uint64_t field_differ[ZR_VSTAGE_FIELDS];
    uint64_t field_max[ZR_VSTAGE_FIELDS]; /* the largest difference, in the units above */
    /* Vertices whose difference in a field exceeds the looser bar of a native variant: one
     * sixteenth in x and y, 4 units of depth, one level of color and fog (0 for the others). */
    uint64_t field_over_bar[ZR_VSTAGE_FIELDS];
    uint64_t triangles;                   /* triangle decisions compared */
    uint64_t triangles_differ;            /* of them, kept by one stage and dropped by the other */
    uint64_t triangles_now_kept, triangles_now_dropped; /* the card's decision where they differ */
} ZrVertexStageDiff;
/* By family and by variant (ZR_VARIANT_, the variant the stage runs after its substitutions),
 * for the integer and the native passes, over every compared frame since the start. The
 * vertices of the second strips (highlight and reflection) count with their run's. */
#define ZR_VSTAGE_VARIANTS 5
typedef struct ZrVertexStageCompare {
    uint64_t frames;
    ZrVertexStageDiff integer[ZR_FAMILY_COUNT][ZR_VSTAGE_VARIANTS], native[ZR_FAMILY_COUNT][ZR_VSTAGE_VARIANTS];
} ZrVertexStageCompare;
/* Safe from any thread. */
void zr_scene_vertex_stage_compare(ZrVertexStageCompare *out);
/* 2D draws since the start that drew with the state a scene draw had set, without setting their
 * own. Where the card decides that every triangle of a strip is dropped it still sets the
 * strip's state, so such a draw could take another state than with the processor: the count
 * tells whether that happens. Safe from any thread. */
uint64_t zr_scene_inherited_state_draws(void);

/* ---- Inspector ---- */

/* What became of one draw item. */
typedef struct ZrSceneItemRecord {
    uint64_t key; /* ZrDrawItem.key */
    char model_name[33], block_name[33];
    uint16_t block, family, variant, pass, sides, flags;
    uint8_t blend;      /* ZR_BLEND_ of the item's state */
    uint8_t joint_mode; /* joints per vertex of the block, 0 for none */
    uint8_t drawn;      /* 0 when the item was skipped */
    uint8_t textured;   /* 1 when its first run found its image */
    uint32_t image;     /* the image of the first run in the texture set, or ZR_IMAGE_NONE */
    uint32_t vertices, triangles_in, triangles_out, strips;
    uint8_t stage; /* ZR_ITEM_STAGE_ */
    uint8_t has_texture_set; /* the item names a texture set, whose content key follows */
    uint8_t texture_set_key[16];
    uint8_t role;       /* ZrDrawItem.role */
    uint32_t light_set; /* ZrDrawItem.light_set */
} ZrSceneItemRecord;

/* The items of the last frame that was submitted or dropped, in draw order, at most
 * ZR_SCENE_RECORD_LIMIT of them. Copies up to capacity records and returns how many the
 * frame had. Safe from any thread. */
#define ZR_SCENE_RECORD_LIMIT 4096
int zr_scene_last_items(ZrSceneItemRecord *out, int capacity);
/* The counters of that frame. */
void zr_scene_last_stats(ZrSceneStats *out);
/* Controls per-item debug records and GPU triangle-count readback: 1 enabled, 0 disabled,
 * -1 auto (follows zr_gpu_pass_timing_state(), enabled until pass timing is turned off). */
void zr_scene_set_debug_stats(int enabled);
int zr_scene_debug_stats(void);
/* The light sets of that frame (zr_scene_add_light_set), set number n at index n - 1. Copies up
 * to capacity sets and returns how many the frame had. Safe from any thread. */
int zr_scene_last_light_sets(ZrSceneLightSet *out, int capacity);

/* What a reader of the game target's depth needs of a scene view with a camera
 * (ZR_VIEW_CAMERA_VALID) to turn the depth of a pixel of its region into a distance.
 *
 * The depth target stores D, 0 to 16777215 with larger values nearer, and a sampled depth is
 * D / 2^24. A view's projection is a perspective one when the stored depth is an affine map of
 * clip z / w, as the game's cameras are: the distance of the point along the camera's view (minus
 * z in the camera's space, which is clip w) is then k / (D - c). The planes of the camera's near_z
 * and far_z store raw_near and raw_far, so (D - raw_far) / (raw_near - raw_far) is the standard
 * reversed depth, 1 at the near plane and 0 at the far one. Pixels whose depth a 2D draw or a
 * clear wrote have no such meaning (ZrSceneStats.depth_writes_after_scene). */
typedef struct ZrSceneViewDepth {
    ZrViewCamera camera; /* the view's camera: view, field of view, aspect, near, far */
    /* The pixels of the drawing space (the game's 512 x 448) that the view shows: its camera's
     * visible window (the clip volume without its guard band), within its scissor when it has one
     * and within the target. x, y, width, height. */
    int16_t region[4];
    float raw_near, raw_far;
    int perspective; /* 1 when the distance below is known */
    float k, c;      /* distance = k / (D - c) */
} ZrSceneViewDepth;
/* The views with a camera of that frame, each different one once, in the order they began. Copies
 * up to capacity and returns how many the frame had. Safe from any thread. */
int zr_scene_last_views(ZrSceneViewDepth *out, int capacity);
/* With the stage on the card, the item records and the triangle counters of a frame are
 * complete once the card's counts came back, a frame or two after it was drawn, and the two
 * calls above give the newest frame that is complete. This waits for the frames submitted so
 * far and for their counts, so that they give the last submitted frame. For the thread that
 * builds frames. */
void zr_scene_settle(ZrContext *c);
/* A panel for the debug overlay that lists those items with their family, vertex counts,
 * texture and blend: zdbg_register_panel(overlay, "Scene", zr_scene_inspector_panel, NULL). */
void zr_scene_inspector_panel(void *user);

ZOHAR_EXTERN_C_END

#endif
