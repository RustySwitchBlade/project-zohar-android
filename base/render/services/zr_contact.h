/* The contact shadows of the dynamic shadows (ZR_SHADOWS_DYNAMIC of zr_scene.h): the small shadows of the key light
 * that the shadow maps miss where a caster touches what it stands on or against, found by a short ray
 * over the picture's depth toward the light, on the render side. Internal to the render services: the
 * frames call them while they execute, at the point of the occlusion. */
#ifndef ZOHAR_ZR_CONTACT_H
#define ZOHAR_ZR_CONTACT_H

#include "zohar/zr.h"
#include "zohar/zr_gpu.h"
#include "zohar/zr_scene.h"
#include "zr_picture.h"
#include "zr_shadow.h"

#include <cstdint>
#include <string>
#include <vector>

namespace zr_contact {

/* The strength of the contact shadows against the shadow maps' darkness (which video.shadow_strength
 * scales), and the length of their rays on the places in heights of a character
 * (zr_picture::kCharacterHeight). */
const float kStrength = 1.0f;
const float kLength = 0.15f;
/* The ray's length on characters and objects against its length on the places: their own contacts
 * (under a chin, an arm against the body) are small, and a long ray across a face would find the
 * nose and the brows. */
const float kCharacterShare = 0.6f;
/* The thickness assumed of a caster behind its front, as a share of the ray's length. A caster is a
 * surface of a character, an enemy, a mech or an object (lit by the scene's lights or of an object): the
 * places hold their own shadows in their paint and cast none. */
const float kThickness = 1.5f;
/* The steps along the ray, and its longest reach on the screen as a share of the picture's height. */
const int kSteps = 12;
const float kLongest = 0.05f;

/* What the contact shadows of a frame read: the game target, its depth, the packed contact-id
 * output (R16UI, preferred) and/or the legacy id output (RG32UI), the frame's main scene view,
 * the target's size, base height (without supersampling) and drawing space, the frame's shadow
 * (its parameters, the light set of its pass and its receivers) and the dither. */
struct Inputs {
    ZrGpuTexture *target = nullptr, *depth = nullptr, *ids = nullptr, *contact_ids = nullptr;
    ZrViewParams view = {};
    int width = 0, height = 0, space_width = ZR_GAME_WIDTH;
    /* Target height without supersampling (defaults to height when <= 0), used to keep contact
     * tracing at half the base resolution under SSAA. */
    int base_height = 0;
    const zr_shadow::Frame *shadow = nullptr;
    bool dither = false;
    /* The occlusion's factor of the same frame and the distances it was taken at (zr_picture::
     * occlusion_result), or null when it did not run: where both darken a pixel, the darker of the two
     * is kept. */
    ZrGpuTexture *occlusion = nullptr, *occlusion_distance = nullptr;
    /* Not null: the last pass, which darkens the target, is left here for the caller to draw. */
    ZrWaitingPass *later = nullptr;
};

struct State;

State *create();
void destroy(ZrGpuDevice *gpu, State *state);
/* Frees what the passes keep (their textures) once the option is off. */
void release(ZrGpuDevice *gpu, State *state);
/* Precompiles the contact-shadow programs for target_format (ZR_GPU_FORMAT_) and either the packed
 * R16UI or legacy RG32UI path without allocating render targets. Returns the number of programs
 * built. */
int prepare(ZrGpuDevice *gpu, State *state, int target_format, bool packed);
/* Records the passes into the device's work, outside any pass. False when they could not run (a
 * program the device cannot build, a view without a depth that is known, a frame without receivers). */
bool run(ZrGpuDevice *gpu, State *state, const Inputs &in);

/* One entry of the receivers' table the passes read: an item's key, its object's number in the shadow
 * map and its flags (bit 0: it loses only the key light's share; bit 1: it belongs to an object, not to
 * the place; bit 2: it is see-through, a model fading in or out, and neither receives nor casts). */
struct Receiver {
    uint64_t key = 0;
    uint32_t owner = 0, flags = 0;
};
/* The receivers of a frame (zr_shadow::Frame.receivers, four words each) as the table: sorted by key,
 * one entry per key. A key that names receivers of several objects keeps the number 0, which excludes
 * no caster, and the flags of its first receiver. */
std::vector<Receiver> receiver_table(const std::vector<uint32_t> &words);
/* The words of the table's texture (two 32-bit unsigned integers per texel, rows of 1024 entries of two
 * texels: the key's low and high word, then the number and the flags), and its height. */
std::vector<uint32_t> table_texels(const std::vector<Receiver> &table, int *height);
/* The source of a program of contact.wgsl by its name: the part every program shares and the program's
 * own section. Empty for a name the file does not have. */
std::string program_source(const char *name);

} // namespace zr_contact

#endif
