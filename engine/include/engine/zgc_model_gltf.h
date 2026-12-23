/* A model twin (zgc_model_twin.h) as glTF 2.0, the editable form of the games' models: the export
 * writes a twin as a .gltf text with a .bin buffer, the import builds a twin from an edited file.
 * Shared by the games' editable forms; each game describes its skeleton, the placement of its
 * blocks and the pictures of its materials (ModelGltfDescription). docs/base/model-forms.md has
 * the layout of the file and what an edit may change.
 *
 * The file:
 *   - node 0, the model, holds the joints and the blocks as children, in that order;
 *   - a joint is a node named as the game names it, in the game's order, with its rest matrix;
 *   - a block is a node "NNN name" with a mesh of the same name: one primitive of triangles per
 *     material of the block, in the order the block's runs first use them. A run, a triangle
 *     strip of the twin, gives its triangles with the strip's alternating winding turned so that
 *     every front face is counter-clockwise. A rigid block's node holds the matrix of its part; a
 *     skinned block uses the skin, whose joints are all the joints;
 *   - the attributes: POSITION, TEXCOORD_0 (the texture coordinates mapped into the picture of the
 *     material's window, so that they fit the PNG of the image), NORMAL (unit length), COLOR_0 (the
 *     console's colour bytes over 255, 128 being full intensity), JOINTS_0 and WEIGHTS_0, and the
 *     game's own arrays as attributes with a leading underscore: _FACE_NORMAL, _NORMAL_INDEX;
 *   - a material per twin material, "material NN", with the picture of its main window as the
 *     base colour texture and every value of the twin's record in extras.zohar_material.
 *
 * The import keeps every block whose triangles, attributes and placement are those the export
 * writes for it, so an unedited file gives the twin back byte for byte, and builds the others
 * from the file. */
#ifndef ZOHAR_ZGC_MODEL_GLTF_H
#define ZOHAR_ZGC_MODEL_GLTF_H

#include "engine/zgc_model_twin.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace zgc {

/* The version of the layout above, in asset.extras.zohar.format. */
const uint32_t kModelGltfFormat = 1;
/* The longest triangle strip an import builds, the room of the vertex programs' input buffer. */
const uint32_t kModelGltfMaxStrip = 60;

/* A joint of the skeleton: its name, its global rest matrix in model space (16 floats, rows
 * first with the translation in the last row, which is glTF's column order), an optional explicit
 * inverse bind matrix (when has_inverse_bind is true; otherwise computed as the inverse of matrix),
 * and its parent joint index (-1 for a root joint directly under node 0). */
struct GltfJoint {
    std::string name;
    float matrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float inverse_bind[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    bool has_inverse_bind = false;
    int32_t parent = -1;
};

/* One animated joint channel inside a GltfAnimation. Each property vector is either empty
 * (constant at the joint's rest pose, no glTF channel emitted), has 1 keyframe (constant non-rest
 * pose held for the clip), or has times.size() keyframes. */
struct GltfAnimationChannel {
    int32_t joint = -1;
    std::vector<float> translation; /* 3 per keyframe */
    std::vector<float> rotation;    /* 4 per keyframe: unit quaternion x, y, z, w */
    std::vector<float> scale;       /* 3 per keyframe */
};

/* One animation clip written to glTF's animations array (read-only reference for 3D tools; ignored
 * on import because the games keep their own motion files). */
struct GltfAnimation {
    std::string name;
    std::vector<float> times; /* seconds, strictly increasing */
    std::vector<GltfAnimationChannel> channels;
};

/* What a game says about a model besides its twin. */
struct ModelGltfDescription {
    std::string game;    /* the game's id */
    std::string path;    /* the game path of the file */
    uint32_t offset = 0; /* where the model lies in the bytes of the path */
    std::vector<GltfJoint> joints;
    /* Per block: the joint whose rest matrix places the block, -1 for none. */
    std::vector<int32_t> block_place;
    /* Per block: for each entry of its joint index list (ModelTwin::joint_indices), the joint it
     * names, -1 for none. */
    std::vector<std::vector<int32_t>> block_joints;
    /* Per material two picture URIs, the main window's and the reflection window's, relative to
     * the folder of the file and with the characters URIs reserve escaped; empty for none. */
    std::vector<std::string> images;
    /* Optional animations baked against the joints above (not required on import). */
    std::vector<GltfAnimation> animations;
};

/* Inverts an affine 4x4 matrix in glTF column order (lane w of columns 0..2 cleared, m[15] = 1).
 * Returns false and writes the identity when the upper 3x3 is singular. */
bool invert_affine_matrix(const float in[16], float out[16]);

/* Builds a GltfAnimation from baked global joint poses.
 *   joint_indices   indices into joints[] that are driven by the pose array;
 *   global_poses    frames * joint_indices.size() * 16 floats (frame-major, then joint_indices
 *                   order, glTF column order).
 * Converts each joint to local TRS relative to its parent in joints[], enforces quaternion sign
 * continuity, prunes channels identical to the rest pose, and collapses constant non-rest channels
 * to a single keyframe. Returns true when at least one animated channel was produced. */
bool build_gltf_animation(const std::string &name, const std::vector<GltfJoint> &joints,
                          const std::vector<int32_t> &joint_indices, const std::vector<float> &times,
                          const std::vector<float> &global_poses, GltfAnimation &out);

/* Writes a twin as glTF: the text, and the buffer that the text names bin_uri. */
bool write_model_gltf(const ModelTwin &twin, const ModelGltfDescription &description, const std::string &bin_uri,
                      std::string &json, std::vector<uint8_t> &bin, std::string &error);

/* Gives the bytes of a buffer a .gltf names by its URI (decoded, relative to the file's folder). */
using GltfResource = std::function<bool(const std::string &uri, std::vector<uint8_t> &out)>;

struct ModelGltfImport {
    ModelTwin twin;
    std::vector<uint32_t> rebuilt;  /* the blocks built from the file */
    bool materials_changed = false; /* a colour value of a material was edited */
    std::vector<std::string> notes; /* what was left out, in plain words */
};

/* Builds a twin from a .gltf (data is its text, resource gives its buffers) or a .glb, starting
 * from original, the twin of the file the forms belong to. False, with the reason, when the file
 * is no glTF or changes what the game relies on: the joints, the blocks, the materials' windows.
 * rebuild_all builds every block from the file, also one the file holds as the export wrote it,
 * for the checks of the import's building. */
bool read_model_gltf(const ModelTwin &original, const ModelGltfDescription &description, const uint8_t *data,
                     size_t size, const GltfResource &resource, ModelGltfImport &out, std::string &error,
                     bool rebuild_all = false);

/* A file of the editable forms of a game path, below its folder "<path>.edit/". */
struct FormFile {
    std::string name;
    std::vector<uint8_t> data;
};

/* The names of a model's forms: "model.gltf" and "model.bin" for the model at the start of the
 * path's bytes, "model@<offset>.gltf" and "model@<offset>.bin" for one at another place in them
 * (a second model of a file, a model inside a chunk of an effect file). */
std::string model_form_name(uint32_t offset, const char *extension);
/* Whether a form's name is that of a model file (.gltf or .glb by the names above), and its offset. */
bool model_form_offset(const std::string &name, uint32_t &offset);

/* The URI of the picture name (such as "03.png") of the game path to, from the folder of the model
 * forms of the game path from, both in the layout of a mod folder (zmod.h): both paths with '\'
 * between their parts, the URI relative ("../../../../textures/data/char/pc/kosmos.xtx/03.png") and
 * escaped (gltf_uri). */
std::string form_picture_uri(const std::string &from, const std::string &to, const std::string &picture);

/* A URI for a relative path: '%', '#', '?' and spaces escaped. */
std::string gltf_uri(const std::string &path);

/* Grows a box (max and min, 3 lanes used) and a sphere (centre and radius) so that they hold the
 * points (4 floats each, 3 used): the box takes in every point, the sphere keeps its centre and
 * takes the largest distance as its radius when that is larger. Returns whether either grew. */
bool grow_bounds(float box_max[4], float box_min[4], float sphere[4], const float *points, size_t count);
/* Whether a box holds the points, within a margin of 0.01. */
bool box_holds(const float box_max[4], const float box_min[4], const float *points, size_t count);

} // namespace zgc

#endif
