/* The vertex stage on the graphics card, inside the render services (not a public interface).
 *
 * The scene service (zr_scene.cpp) decides per model block whether its vertices are computed by
 * the card, uploads the block's arrays into the model arena once, and gives each frame the
 * parameters of its views, items and runs. The frame (zr_frame.cpp) carries them to the thread
 * that executes it, which writes them, records the vertex pass and the triangle pass before the
 * frame's first render pass, and draws the runs from the passes' output.
 *
 * Layout of the parameters (words, read by vstage_vertices.wgsl and vstage_triangles.wgsl):
 * a header of 20 words (where each table starts, the number of groups, of vertices, of runs and
 * of second-strip vertices), then the tables. The fog table (256 floats, fog / 255 of convert for
 * each fog byte) and the normal table (the 114 unit vectors of the map blocks' normal indices, 3
 * floats each) come first and do not change; the views, the lights, the materials, the items,
 * their extensions, the runs, the workgroup table, the joint lists, the joint matrices and the
 * items' records of the frame before follow.
 * Lights, materials and joint matrices are kept once per frame however many items or runs name
 * them: an item names its light record, a run its material record, and a skinned item lists the
 * places of its matrices in the frame's matrix table.
 *
 * The arrays of a block on the card lie in the model arena with a block record in front of them
 * (kBlockWords words), written once with the arrays: a run names its block record and its first
 * vertex within the block.
 *
 * The output vertices: the main vertex of every card vertex in run order, then the vertices of
 * the second strips (the highlight strip of the two-strip programs and the reflection strip),
 * beside the main vertices: the second vertex of main vertex v is v among the second vertices,
 * whose number is the highest main vertex with a second strip plus one. A second strip is drawn
 * with the indices of its run and a base vertex that leads to its own vertices, or as the second
 * layer of its run's draw, whose vertex stage reads both.
 *
 * The triangle pass also counts per item the triangles kept, those dropped by the clip rule and
 * those dropped by the face test. The counts come back to the processor a frame or two later,
 * without a wait, and complete the item records and the counters of their frame. */
#ifndef ZOHAR_RENDER_ZR_VSTAGE_H
#define ZOHAR_RENDER_ZR_VSTAGE_H

#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace zr_vstage {

const uint32_t kViewWords = 12;
const uint32_t kItemWords = 56;
const uint32_t kRunWords = 8;
const uint32_t kItemExtraWords = 72;
const uint32_t kLightWords = 92;
const uint32_t kMaterialWords = 42;
const uint32_t kBlockWords = 12;
const uint32_t kPreviousWords = 28;
const uint32_t kHeaderWords = 20;
const uint32_t kFogWords = 256;
const uint32_t kNormalTableWords = 114 * 3;
const uint32_t kCounterWords = 3; /* per item: kept, dropped by the clip rule, dropped by the face test */
const uint32_t kGroupSize = 64;   /* invocations of a workgroup of the vertex and triangle passes */
const uint32_t kNone = 0xFFFFFFFFu;

/* Words of the header. */
enum {
    kHeadViews = 0,
    kHeadItems = 1,
    kHeadRuns = 2,
    kHeadGroups = 3,
    kHeadGroupCount = 4,
    kHeadVertices = 5,
    kHeadFog = 6,
    kHeadRunCount = 7,
    kHeadItemExtras = 8,
    kHeadLights = 9,
    kHeadBones = 10,
    kHeadSeconds = 11,
    kHeadMaterials = 12,
    kHeadBoneLists = 13,
    kHeadNormalTable = 14,
    /* Bit 0: unsnapped screen positions; bit 1: count triangles in triangle_pass; bit 2: motion vectors. */
    kHeadFlags = 15,
    kHeadPrevious = 16, /* per item: its record of the frame before, or kNone */
    kHeadPreviousRecords = 17,
    kHeadJitter = 18 /* x and y: the offset of the vertices in units of the drawing space (zr_frame_jitter) */
};
/* Words of an item's record of the frame before (zr_scene_history.h): what the vertex pass takes to
 * compute where each vertex was, for the motion output. */
enum {
    kPrevClip = 0,   /* the part times the view's clip matrix */
    kPrevScale = 16, /* x and y */
    kPrevOffset = 18,
    kPrevOrigin = 20, /* the draw origin in sixteenths, x and y as integers */
    kPrevBones = 22,  /* where the list of the joint matrices starts among the joint lists */
    kPrevBoneCount = 23,
    kPrevShapeShift = 24, /* the shape weight's whole part, fraction and 1 - fraction */
    kPrevShapeFraction = 25,
    kPrevShapeRest = 26,
    kPrevFlags = 27 /* kPrevFlag bits */
};
enum {
    kPrevFlagPose = 1u << 0,   /* the positions before the clip product are this frame's */
    kPrevFlagMirror = 1u << 1, /* the mirror of the frame before */
    kPrevFlagBlend = 1u << 2   /* the shape blend of the positions with the weight of the frame before */
};
/* Words of an item record. */
enum {
    kItemClip = 0,
    kItemView = 16,
    kItemFlags = 17, /* kFlag bits */
    kItemFog = 20,
    kItemMultiply = 24,
    kItemLight = 28,   /* the item's light record */
    kItemExtra = 29,   /* the item's extension, or kNone */
    kItemFogByte = 30, /* the fog byte of the families with one fog value per model */
    kItemFlatColor = 31,
    /* The block's space to the world (ZrDrawItem.world_matrix): rows 0 to 3 without lane w. */
    kItemWorld = 32,
    /* The normals' matrix of the world matrix, the transpose of its inverse: 3 rows of 3. */
    kItemNormalMatrix = 44,
    kItemKey = 53, /* ZrDrawItem.key, low word first */
    kItemCameraY = 55 /* unused; world camera position lives in the view record */
};
/* Bits of an item's flags. The program is the ColorProgram of zr_scene.cpp, the blend 1 for
 * colors and 2 for positions and normals, the joint mode that of the block. */
enum {
    kFlagLit = 1u << 0,
    kFlagNoFog = 1u << 1,
    kFlagSidesShift = 2, /* 2 bits, ZR_SIDES_ */
    kFlagFogConstant = 1u << 4,
    kFlagPointLights = 1u << 5,
    kFlagAddSkinned = 1u << 6,
    kFlagNormalize = 1u << 7,
    kFlagProgramShift = 8, /* 2 bits */
    kFlagSkinned = 1u << 10,
    kFlagMirror = 1u << 11,
    kFlagBlendShift = 12, /* 2 bits */
    kFlagLanes3 = 1u << 14,
    kFlagAddRigid = 1u << 15,
    kFlagJointShift = 16,            /* 3 bits */
    kFlagFrontPrograms = 1u << 19,   /* the front face programs of the rigid ADD family */
    kFlagRawPointNormals = 1u << 20, /* the point lights see the normal before the normalisation */
    kFlagFlat = 1u << 21,            /* one color for every vertex: kItemFlatColor */
    kFlagNoClipTest = 1u << 22,      /* the silhouette: only a vertex that cannot be divided is left out */
    kFlagAlpha110 = 1u << 23,        /* the alpha limit of the silhouette, 110 in place of 128 */
    kFlagHardStep = 1u << 24,        /* the step of the projected texture */
    kFlagProjector = 1u << 25,       /* s and t from the projector: the extension's matrix and window */
    kFlagPixelLight = 1u << 26,      /* lit per pixel: the surface's color before light is the vertex color */
    kFlagAlphaFade = 1u << 27,       /* the fade of the alpha by a plane (ZrDrawItem.alpha_fade): kExtFade */
    kFlagPlaneDrop = 1u << 28,       /* vertices beyond two planes are dropped (ZrDrawItem.plane_drop): kExtPlanes */
    kFlagFacingDrop = 1u << 29,      /* vertices turned away are dropped (ZrDrawItem.facing_drop): kExtFacing */
    /* s and t from the place on the screen of a point near the vertex (ZrDrawItem.screen_sample): the
     * window in kExtProjectionWindow, the camera that of the item's light record */
    kFlagScreenSample = 1u << 30,
    kFlagCameraValid = 1u << 31
};
/* Words of an item's extension. */
enum {
    kExtBones = 0, /* where the item's list of joint matrices starts among the joint lists */
    kExtBoneCount = 1,
    kExtShapeShift = 3, /* the whole part of the shape weight, as an integer */
    kExtShapeFraction = 4,
    kExtShapeRest = 5,
    kExtRotation = 6, /* 1 when the reflection is turned */
    kExtReflectionWindow = 8,
    kExtReflectionRotation = 12,
    kExtProjector = 24,
    kExtProjectionWindow = 40,
    kExtFade = 48, /* the 7 values of ZrDrawItem.alpha_fade */
    kExtPlanes = 56, /* the 8 values of ZrDrawItem.plane_drop */
    kExtFacing = 64  /* the 8 values of ZrDrawItem.facing_drop */
};
/* Words of a light record. */
enum {
    kLightDirection = 0, /* 3 directions of 4 words */
    kLightColor = 12,    /* 3 colors of 4 words */
    kLightAmbient = 24,
    kLightCamera = 28,
    kLightPointPosition = 32,
    kLightPointColor = 44,
    kLightPointCount = 56,
    kLightProgram = 57, /* ZR_LIGHT_PROGRAM_ */
    kLightFlags = 58,   /* ZrLightParams.flags (ZR_LIGHT_ bits) */
    /* The program of six lights and the split ambient (ZR_LIGHT_PROGRAM_SIX_SPLIT): the lights 3 to
     * 5 (3 directions, then 3 colors, of 4 words), the lower ambient and the split axis. */
    kLightDirectionMore = 60,
    kLightColorMore = 72,
    kLightAmbientLower = 84,
    kLightSplitAxis = 88
};
/* Words of a material record: what draw_item derives per run from the material and the item. */
enum {
    kMatColor = 0, /* the material color times the multiply color, lane w the alpha */
    kMatMap = 4,   /* u scale, u offset, v scale, v offset */
    kMatSpecular = 8,
    kMatSquarings = 11,
    kMatSpecularColor = 12,
    kMatReflectionMap = 15,
    kMatReflectionColor = 19,
    /* The light record of the run's material (ZrDrawItem.material_lights), or kNone for the item's. */
    kMatLight = 20,
    /* Added to the offset of the screen depth: the map program's move of a material toward the
     * camera (StageInput.depth_offset). */
    kMatDepthOffset = 21,
    kMatMultiply = 24, /* the run's multiply color (ZrDrawItem.material_multiply or multiply_color) */
    /* The routine of the material in the six-light program (ZR_MATERIAL_PROGRAM_, ZrMaterialProgram):
     * the program, 1 when the strip highlight takes the vertex's fade factor, and the second strip's
     * scroll and scale. The specular factor is kMatSpecular. The vertex colour program has the
     * environment routine (3), the point highlight (5) and the emboss routine (6). */
    kMatSixProgram = 28,
    kMatFadeSpecular = 29,
    kMatSecondScroll = 30,
    kMatSecondScale = 32,
    /* The scroll of the run's first layer (ZrDrawItem.material_scroll or uv_scroll). */
    kMatScroll = 34,
    /* The fade of the alpha by the distance from the camera: start and range, a range of 0 for none
     * (ZrMaterialProgram.distance_fade, the vertex colour program). */
    kMatDistanceFade = 36,
    /* The point of the vertex colour program's point highlight (ZrMaterialProgram.point). */
    kMatPoint = 38,
    /* The scale of light 0's direction in the emboss routine's shift (ZrMaterialProgram.emboss_scale). */
    kMatEmboss = 41
};
/* Words of a block record in the arena: where the block's arrays are (kNone for one it lacks). */
enum {
    kBlockPositions = 0,
    kBlockTexT = 1,
    kBlockNormals = 2,
    kBlockColors = 3,
    kBlockColorKind = 4, /* 0 none, 1 floats, 2 bytes, 3 signed bytes */
    kBlockFaceNormals = 5,
    kBlockJointIndices = 6,
    kBlockJointWeights = 7,
    kBlockMorph = 8,
    kBlockMorphQuadwords = 9, /* shape target quadwords per vertex */
    kBlockNormalIndices = 10, /* a byte address (4 times the word), or kNone */
    kBlockEmboss = 11         /* the emboss vectors, 9 words per vertex, or kNone */
};
/* Words of a run record. */
enum {
    kRunItem = 0,
    kRunCount = 1,
    kRunFirst = 2,
    kRunBlock = 3, /* the block record in the arena */
    kRunLocal = 4, /* the run's first vertex within its block */
    kRunMaterial = 5,
    kRunModes = 6, /* bits 0 and 1 the face mode (0 none, 1 stored face normals, 2 from the
                    * positions), bits 2 and 3 the second strip (1 the highlight strip, 2 the
                    * reflection strip, 3 the second strip of a routine of the six-light program),
                    * bit 4 keeps triangles beyond the original clip volume (kRunKeepBeyond),
                    * bit 5 keeps sloped/non-vertical triangles beyond the clip volume (kRunKeepSloped) */
    kRunSecond = 7 /* where the second strip's vertices start among the second vertices (the run's first
                    * vertex), or kNone */
};
const uint32_t kRunKeepBeyond = 1u << 4;
const uint32_t kRunKeepSloped = 1u << 5;

enum Variant { kInteger = 0, kNative = 1, kVariants = 2 };

/* Words of model arrays to write into the arena at a word offset. */
struct Upload {
    uint64_t offset = 0;
    std::vector<uint32_t> words;
};

/* The first place of each hash in a table that is filled anew in every picture. A flat array that is emptied by a new
 * stamp: it is never freed, and a look-up reads one place in most cases. */
class HashIndex {
  public:
    /* The place of a hash, kNone when it has none. */
    uint32_t find(uint64_t hash) const {
        const Slot &s = slots[place(hash)];
        return s.stamp == stamp ? s.at : kNone;
    }
    /* Gives a hash without a place one. */
    void add(uint64_t hash, uint32_t at) {
        if ((used + 1) * 2 > slots.size()) {
            std::vector<Slot> old(slots.size() * 2);
            old.swap(slots);
            for (const Slot &s : old)
                if (s.stamp == stamp)
                    slots[place(s.hash)] = s;
        }
        slots[place(hash)] = Slot{hash, at, stamp};
        used++;
    }
    void clear() {
        used = 0;
        if (++stamp == 0) {
            slots.assign(slots.size(), Slot{});
            stamp = 1;
        }
    }

  private:
    struct Slot {
        uint64_t hash = 0;
        uint32_t at = 0, stamp = 0;
    };
    size_t place(uint64_t hash) const {
        size_t i = static_cast<size_t>(hash ^ hash >> 32) & (slots.size() - 1);
        while (slots[i].stamp == stamp && slots[i].hash != hash)
            i = (i + 1) & (slots.size() - 1);
        return i;
    }
    std::vector<Slot> slots = std::vector<Slot>(1024); /* a power of two */
    uint32_t stamp = 1;
    size_t used = 0;
};

/* What one frame gives to the card. Built by the thread that builds the frame and owned by the
 * frame, read by the thread that executes it. */
struct Frame {
    int variant = kInteger;      /* the variant whose output is drawn, or the compared one */
    bool compare = false;        /* the processor's vertices are drawn, the card's are compared */
    bool compare_native = false; /* the native variant is computed and compared as well */
    uint64_t serial = 0;         /* the frame's number among the frames with card work, from 1 */
    std::vector<Upload> uploads; /* arrays of blocks that went to the card with this frame */
    uint64_t arena_words = 0;    /* the arena the uploads and the runs need */
    /* The tables. groups: for each workgroup of 64 vertices, the run that holds its first. */
    std::vector<uint32_t> views, items, runs, groups;
    /* The extensions of items that need more than the base record, the light and material
     * records, the joint matrices and the lists of the skinned items. */
    std::vector<uint32_t> item_extras, lights, materials, bones, bone_lists;
    /* Per item the place of its record of the frame before (kNone for an item without motion),
     * and those records. */
    std::vector<uint32_t> previous, previous_records;
    /* The records by the hash of their words, for the frame's other users of the same. */
    HashIndex light_index, material_index, bone_index;
    /* The list of the last skinned item, which the next item with the same matrices takes too. */
    uint32_t last_bone_list = kNone, last_bone_count = 0;
    std::vector<float> last_bones;
    uint32_t vertices = 0, triangles = 0, seconds = 0;
    /* The positions are not cut to sixteenths of a pixel (zr_frame_unsnapped). */
    bool no_snap = false;
    bool count_triangles = false; /* count kept/rejected/culled triangles per item for debug stats */
    bool motion = false;          /* compute previous-frame vertex motion for ZR_GPU_OUTPUT_MOTION */
    /* The offset of the vertices in units of the drawing space (zr_frame_jitter). */
    float jitter[2] = {0.0f, 0.0f};
    /* The comparison: the processor's device vertices, its flags (bit 0 outside the clip
     * volume, bit 1 dropped by the face test) and the family and variant of each run. */
    std::vector<ZrGpuVertex> expected, expected_second;
    std::vector<uint8_t> expected_flags;
    std::vector<uint8_t> run_family, run_variant;
    void clear() {
        uploads.clear();
        arena_words = 0;
        views.clear();
        items.clear();
        runs.clear();
        groups.clear();
        item_extras.clear();
        lights.clear();
        materials.clear();
        bones.clear();
        bone_lists.clear();
        previous.clear();
        previous_records.clear();
        light_index.clear();
        material_index.clear();
        bone_index.clear();
        last_bone_list = kNone;
        last_bone_count = 0;
        last_bones.clear();
        vertices = triangles = seconds = 0;
        no_snap = false;
        count_triangles = false;
        motion = false;
        jitter[0] = jitter[1] = 0.0f;
        expected.clear();
        expected_second.clear();
        expected_flags.clear();
        run_family.clear();
        run_variant.clear();
        compare = compare_native = false;
        serial = 0;
        variant = kInteger;
    }
};

struct Context;

/* Per render context. Created with the context, on its device. */
Context *context_create(ZrGpuDevice *gpu);
void context_destroy(Context *c);
ZrGpuDevice *context_gpu(Context *c);

/* The stage chosen (ZR_VERTEX_STAGE_) and the one in use after the fallback. */
std::atomic<int> &requested_mode(Context *c);
std::atomic<int> &active_mode(Context *c);
/* 0 not tried, 1 the self-test passed, -1 compute missing or the self-test failed. */
std::atomic<int> &card_state(Context *c);
/* 1 when the comparison computes the native variant as well. */
std::atomic<int> &compare_native(Context *c);
/* Builds the passes of a variant, once. For the thread that builds frames, with the render
 * thread idle. False when they cannot be built. */
bool build(Context *c, int variant);

/* The model arena, for the thread that builds frames. Sizes and offsets in words. submitted is
 * zr_context_submitted at the call: a range freed while a frame is built may still be read by
 * that frame, so it is given out again only once that frame has been submitted. */
bool arena_alloc(Context *c, uint64_t words, uint64_t *offset, uint64_t submitted);
void arena_free(Context *c, uint64_t offset, uint64_t words, uint64_t submitted);
uint64_t arena_live_words(Context *c);
uint64_t arena_size_words(Context *c);
/* Largest number of vertices one frame may give the card. */
uint64_t frame_vertex_limit(Context *c);
/* The serial of the next frame with card work, from 1. For the thread that builds frames. */
uint64_t next_serial(Context *c);

/* For the thread that executes frames. Applies only persistent arena growth and mesh uploads
 * without running the vertex pass (used when skipping GPU drawing of earlier frames). Returns
 * true if any GPU upload was queued. */
bool apply_uploads(Context *c, Frame *f);
/* Before the frame's first render pass: the uploads, the parameters and the passes. */
void execute_before(Context *c, Frame *f);
/* The buffers the frame's card draws read. */
void draw_buffers(Context *c, ZrGpuBuffer **vertices, ZrGpuBuffer **indices);
/* The ZrGpuSurface of the card's output vertices, at their places: the vertex pass writes each
 * vertex's position in the frame before, its position in the world and its normal there. */
ZrGpuBuffer *surface_buffer(Context *c);
/* After the frame's work was submitted: the comparison of a compare frame (it waits for the card). */
void execute_after(Context *c, Frame *f);

/* The triangle counts of a frame's card items (kCounterWords per item, in the order of the
 * frame's card items), by the frame's serial: 1 when they came back and are in counts, 0 while
 * they have not, -1 when they will not come (no counts were recorded for that serial, or their
 * read failed). With wait the call waits for the device. For the thread that executes frames,
 * or another thread while that one is idle. */
int take_counts(Context *c, uint64_t serial, std::vector<uint32_t> &counts, bool wait);

/* A frame's item records and counters that wait for the card's triangle counts. */
struct Deferred {
    uint64_t serial = 0;   /* the frame's card serial */
    uint64_t sequence = 0; /* the frame's place among all frames, for the newest-first rule */
    std::vector<ZrSceneItemRecord> records;
    std::vector<ZrSceneLightSet> light_sets;
    std::vector<ZrSceneViewDepth> views;
    ZrSceneStats stats = {};
    std::vector<uint32_t> item_records; /* per card item, its record or kNone */
    std::vector<uint32_t> counts;       /* kCounterWords per card item, once they came */
    int state = 0;                      /* 1 the counts came, -1 they will not */
};
/* Keeps a frame's records until its counts come. */
void defer(Context *c, Deferred &&d);
/* Moves the kept frames whose counts came back, or will not come, into out, oldest first. With
 * wait, waits for all of them. The threads of take_counts. */
void collect(Context *c, std::vector<Deferred> &out, bool wait);

/* Runs a frame's passes at once and reads the outputs back: device vertices (8 words each, the
 * main vertices and then the second vertices), flag words, indices and the per item counts. For
 * the self-test, with the render thread idle. */
bool run_now(Context *c, Frame *f, int variant, std::vector<uint32_t> &vertices, std::vector<uint32_t> &flags,
             std::vector<uint32_t> &indices, std::vector<uint32_t> &counts);

/* The comparison counters since the start, and their reset. */
void compare_totals(ZrVertexStageCompare *out);
void compare_reset();

/* 2D draws that took the state a scene draw had set instead of setting their own. */
extern std::atomic<uint64_t> inherited_state_draws;

} // namespace zr_vstage

/* zr_frame.cpp: the card stage of a context and of a frame, and the frame's scene draws. */
zr_vstage::Context *zr_frame_vstage_context(ZrContext *c);
zr_vstage::Frame *zr_frame_vstage(ZrFrame *f);
/* The state of a scene draw: like zr_2d_set_state, and marks the state as the scene's. */
void zr_frame_scene_state(ZrFrame *f, const ZrState *state);
/* A scene draw on the processor: zr_2d_indexed with the scene's state. xyz, when not null, gives
 * each vertex's final device x, y and z (3 floats per vertex: snapped or unsnapped screen
 * coordinates and exact float depth, or direct homogeneous clip-space coordinates when q == 0).
 * surface, when not null, gives what the extra outputs know of each vertex (ZrGpuSurface): its
 * position in the frame before, which the draw writes to the motion output, and its place in the
 * world. Without it the vertices have none. */
void zr_frame_scene_indexed(ZrFrame *f, const Zr2dVertex *vertices, int vertex_count, const uint32_t *indices,
                            int index_count, const float *xyz = nullptr, const ZrGpuSurface *surface = nullptr,
                            const Zr2dVertex *second = nullptr);
/* The second layer of the scene draws from now on, set after their state and their lighting record:
 * a second strip of the state second over the same triangles, with the lighting record lighting (0
 * for none), drawn in the same draw (ZrGpuPipelineDesc.second). Returns whether it can be: the first
 * strip's state is opaque and writes depth, the second adds to the pixels the first wrote, and the
 * debug views do not keep the frame (see second_fits in zr_frame.cpp). Every alpha byte of the
 * second strip's vertices lies in alpha_low to alpha_high, which decides which of its draws reach a
 * pixel. When it returns false the second strip is a draw of its own. A draw of the processor's
 * vertices gives the second strip's vertices to zr_frame_scene_indexed (second); a draw of the
 * card's output finds them where the card writes them. Null ends the layer. */
bool zr_frame_scene_second(ZrFrame *f, const ZrState *second, uint32_t lighting, int alpha_low = 0,
                           int alpha_high = 255, int first_low = 0, int first_high = 255);
/* Whether the draws of a state can blend with a factor above 1.0 (an alpha or FIX above 128 as C of
 * a blend that is not an addition or a subtraction) when every vertex alpha byte lies in alpha_low to
 * alpha_high: the device then draws the pixels above 1.0 in pairs of draws in the order of the
 * primitives, which it can join only for vertices it sees (render-device.md). */
bool zr_frame_blend_above_one(const ZrFrame *f, const ZrState *state, int alpha_low, int alpha_high);
/* Whether the scene draws from now on write the extra outputs that describe a surface (normal,
 * base color, identity) where they write depth: the draws of a surface's main item and of its
 * depth pass. The others write the motion alone and leave those as the surface under them has
 * them. */
void zr_frame_scene_surface_outputs(ZrFrame *f, bool writes);
/* The share of the reflection strip of the surfaces the scene draws from now on draw, 255 for all of
 * it and 0 for a surface without one, which those that describe a surface write to the reflect
 * output while a reader asks for it (ZR_GPU_OUTPUT_REFLECT, zr_reflect.h). */
void zr_frame_scene_reflect(ZrFrame *f, int share);
/* The lighting record of the scene draws from now on, which then light each pixel with it
 * (ZrGpuLighting, ZrGpuPipelineDesc.lighting), or null for the light their vertices carry. The
 * record is copied, and equal records are kept once per frame. Returns the record's number in the
 * frame (0 for null), which zr_frame_scene_lighting_number takes to name it again. Such draws take
 * their vertices' ZrGpuSurface, so they are scene draws with one. */
uint32_t zr_frame_scene_lighting(ZrFrame *f, const ZrGpuLighting *record);
void zr_frame_scene_lighting_number(ZrFrame *f, uint32_t number);
/* The level of detail of the scene draws' texture from now on, where their image has smaller levels
 * (ZrGpuDrawParams.levels), or null for level 0. Their second layer samples level 0. */
void zr_frame_scene_texture_levels(ZrFrame *f, const ZrGpuTextureLevels *levels);
/* The lighting mode of the frames a context begins (ZR_LIGHTING_, zr_scene_set_lighting). */
std::atomic<int> &zr_context_lighting(ZrContext *c);
/* Whether the frame's game target is larger or smaller than the drawing space (a raised internal
 * resolution): its scene positions keep their fraction instead of the original's sixteenths of a
 * pixel, which would place geometry on a grid coarser than the target's pixels. */
bool zr_frame_unsnapped(const ZrFrame *f);
/* The offset of the scene's vertices of a frame, in pixels of its game target, x right and y down:
 * added after the cut to sixteenths of a pixel, to the vertices and to their positions of the
 * frame before, so that the motion output leaves it out. The silhouette family, which draws into
 * an auxiliary target, has none. It is the context's offset when the frame began, 0 unless
 * zr_context_set_jitter set another. A picture drawn with an offset other than 0 is not the
 * original's. */
void zr_frame_jitter(const ZrFrame *f, float out[2]);
/* The offset of the scene's vertices for the frames begun from now on. For the thread that builds
 * frames. */
void zr_context_set_jitter(ZrContext *c, float x, float y);
/* A scene draw of count indices from first_index on of the card's output, with the scene's state.
 * For a second strip (second true), every index is moved by the frame's number of main card
 * vertices plus delta, which leads from a run's own vertices to those of its second strip.
 * Every vertex alpha byte the card writes for the strip lies in alpha_low to alpha_high, so that
 * variants of an alpha-tested state that cannot reach a pixel are left out. Returns the number
 * of variants left out. */
int zr_frame_card_draw(ZrFrame *f, uint32_t first_index, uint32_t count, bool second = false, int64_t delta = 0,
                       int alpha_low = 0, int alpha_high = 255);
/* Adds count indices from first_index on of the card's output to the frame's last command, where that
 * is the one draw that the frame's last zr_frame_card_draw of main vertices gave and its indices end
 * at first_index: what the calls of that draw give again for the indices that follow, when the
 * caller makes them with the same state, second layer, lighting record, outputs and alpha range and
 * nothing else was drawn since. False (nothing added) when the last command is not such a draw. */
bool zr_frame_card_continue(ZrFrame *f, uint32_t first_index, uint32_t count);
/* convert of zr_frame.cpp: the device vertex of a 2D vertex. */
void zr_frame_convert(const Zr2dVertex *v, ZrGpuVertex *out);
/* zr_scene.cpp: the 114 unit vectors that normal indices select, 3 floats each. */
const float *zr_scene_normal_table();
/* zr_scene.cpp: the alpha bytes the vertex stage writes for k times a vertex alpha c, for every c
 * from c_low to c_high: color_byte of the product with the given limit (a whole number of 255 or
 * less), whatever the rounding of the product. margin widens the range by that many steps on each
 * side. False when no range is known (a product below 0 or not a number): every byte is possible. */
bool zr_scene_alpha_product(double k, double c_low, double c_high, double limit, int margin, int *low, int *high);
/* The check of the card's alpha ranges, on with ZOHAR_CARD_ALPHA_CHECK=1 in the environment or
 * with zr_scene_alpha_check_enable: every strip drawn from the card's output is also run through
 * the processor's stage, and its vertex alphas are compared with the range its draw gave. Counts
 * since the start: strips checked, their vertices inside the clip volume, strips with an alpha
 * outside their range, variants left out by a range, and those of them whose strip has an alpha
 * outside its range. */
struct ZrAlphaCheck {
    uint64_t strips, vertices, outside, left_out, left_out_outside;
};
void zr_scene_alpha_check_enable(bool on);
void zr_scene_alpha_check_totals(ZrAlphaCheck *out);

#endif
