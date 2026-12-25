/* The shadow maps of a frame (zr_scene.h, ZR_SHADOWS_DYNAMIC): what the scene renderer hands the
 * frame for the depth passes that run before the frame's own, and the place of the casters' arrays
 * in the context's buffers. Internal to the render services. */
#ifndef ZOHAR_ZR_SHADOW_H
#define ZOHAR_ZR_SHADOW_H

#include "zohar/zr.h"
#include "zohar/zr_gpu.h"

#include <atomic>
#include <cstdint>
#include <vector>

namespace zr_shadow {

/* The cascades of a frame. */
const int kCascades = 3;

/* One draw of a depth pass: the indices of a caster's arrays, its record, and the image an alpha
 * test reads or null. */
struct Draw {
    uint32_t layer = 0;
    uint32_t first_index = 0, count = 0;
    int32_t base_vertex = 0;
    uint32_t record = 0;
    ZrImage *alpha_image = nullptr;
    int sampler = 0;
};

/* The casters' arrays live in two buffers of the context, filled as blocks are first drawn into a
 * shadow map: vertex_used vertices and index_used indices. When they are full they start again,
 * larger, under a new generation, and every block is written again at its next draw. Kept by the
 * thread that builds frames. */
struct Arena {
    uint64_t generation = 0;
    uint64_t vertex_capacity = 0, vertex_used = 0;
    uint64_t index_capacity = 0, index_used = 0;
    /* A block found no room: the next shadow pass, of whichever frame, starts a larger arena. The
     * flag lives here, with the arena, and not with a frame's scene: the scenes of freed frames
     * serve later frames in an order that follows the render thread's progress. */
    bool full = false;
};

/* What a frame's shadow passes draw, and what its lit draws read. */
struct Frame {
    int size = 0;     /* the map's texels along a side */
    int cascades = 0; /* 0: no shadow passes */
    bool windowed = false; /* the layers hold only the casters' part of their cascades: one without casters is not drawn */
    int rect[kCascades][4] = {}; /* windowed: the texels of each layer its casters may cover (x, y, width, height) */
    uint32_t max_owner = 0; /* highest caster owner ID in this frame */
    ZrGpuShadowReceive receive = {};
    /* The arena of the frame: its generation and size, and the arrays to write into it. */
    uint64_t generation = 0, vertex_capacity = 0, index_capacity = 0;
    std::vector<uint64_t> vertex_offsets, index_offsets; /* where each upload starts */
    std::vector<uint32_t> vertex_counts, index_counts;
    std::vector<ZrGpuShadowVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<ZrGpuShadowItem> items;
    std::vector<float> bones; /* 16 per matrix */
    std::vector<ZrGpuShadowDraw> records;
    std::vector<Draw> draws;
    std::vector<Draw> receiver_draws;
    /* The contact shadows of the frame (part of the dynamic shadows, zr_contact.h): on, their strength and the
     * length of their rays on the places in the world; the light set of the shadow pass, whose key
     * light's share a lit surface in a shadow loses; and the receivers of the shadow, four words each:
     * the item's key (low word, then high), its object's number in the map, and its flags
     * (zr_contact::Receiver: 1 it loses only the key light's share, ZR_GPU_LIGHT_SHADOW_SHARE; 2 it
     * belongs to an object; 4 it is see-through). */
    bool contact = false;
    bool has_contact_receivers = false;
    bool has_contact_casters = false; /* a drawn surface that can cast a contact shadow */
    float contact_strength = 0, contact_length = 0;
    float light_direction[3][3] = {}, light_color[3][3] = {}, light_ambient[3] = {};
    int light_key = 0;
    std::vector<uint32_t> receivers;
    void clear() {
        size = cascades = 0;
        windowed = false;
        max_owner = 0;
        receive = ZrGpuShadowReceive{};
        vertex_offsets.clear();
        index_offsets.clear();
        vertex_counts.clear();
        index_counts.clear();
        vertices.clear();
        indices.clear();
        items.clear();
        bones.clear();
        records.clear();
        draws.clear();
        receiver_draws.clear();
        contact = false;
        has_contact_receivers = false;
        has_contact_casters = false;
        receivers.clear();
    }
};

} // namespace zr_shadow

/* The frame's shadow data, made on first use. */
zr_shadow::Frame *zr_frame_shadow(ZrFrame *f);
/* The context's arena bookkeeping, for the thread that builds frames. */
zr_shadow::Arena &zr_context_shadow_arena(ZrContext *c);
/* The shadow mode, the map's size, the scale of the shadows' darkness and the softness of the
 * edges of the frames a context begins (zr_scene_set_shadows and its kin). */
std::atomic<int> &zr_context_shadows(ZrContext *c);
std::atomic<int> &zr_context_shadow_size(ZrContext *c);
std::atomic<float> &zr_context_shadow_strength(ZrContext *c);
std::atomic<float> &zr_context_shadow_softness(ZrContext *c);
/* The size of the game's world against the shadows' distances (zr_scene_set_shadow_scale). */
std::atomic<float> &zr_context_shadow_scale(ZrContext *c);
/* Internal extra-output requests (e.g., dynamic shadows' contact pass), kept separate from external
 * zr_context_outputs_ask readers so post-scene passes can drop MRT attachments once internal
 * consumers have finished reading them. */
void zr_context_outputs_ask_internal(ZrContext *c, int kinds);
void zr_context_outputs_release_internal(ZrContext *c, int kinds);
/* The packed 16-bit contact-shadow receiver word of the scene draws from now on
 * (ZR_GPU_OUTPUT_CONTACT, ZrGpuDrawParams.contact): 0 for non-receivers. */
void zr_frame_scene_contact(ZrFrame *f, uint16_t contact);
#endif
