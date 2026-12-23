/* Episode I skeleton (.jnt) and animation pack (.fpk / FCV2) reader and evaluator for glTF export.
 * Reconstructs the real joint parent-child hierarchy from .jnt files and bakes .fpk animations
 * (including analytical 2-link / N-link IK chains, rotation limits and FCV2 Hermite splines) into
 * glTF animations. */
#ifndef ZOHAR_X1_MOTION_H
#define ZOHAR_X1_MOTION_H

#include "engine/zgc_model_gltf.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace x1 {

struct JntChannel {
    uint16_t type = 0;
    uint16_t interp_flags = 0;
    uint16_t parent = 0; /* channel->matrix_index */
    float translation[3] = {0, 0, 0};
    float rotation[3] = {0, 0, 0}; /* angles[0]=Z, angles[1]=Y, angles[2]=X */
    float translation_direction = 0.0f;
    bool has_limits = false;
    uint16_t limit_flags = 0;
    float limit_min[3] = {0, 0, 0};
    float limit_max[3] = {0, 0, 0};
};

struct JntFile {
    uint16_t version = 0;
    uint16_t channel_limit = 0;
    uint16_t primary_id = 0;
    uint16_t secondary_id = 0;
    uint32_t attribute_key = 0;
    std::string attribute_name;
    std::vector<JntChannel> channels;
    /* Mapping from channel index -> skin joint index (0 .. lex_joint_count - 1), or -1. */
    std::vector<int32_t> channel_to_skin_joint;
    /* Mapping from skin joint index -> channel index, or -1. */
    std::vector<int32_t> skin_joint_to_channel;
};

/* Parses a .jnt binary file. Returns false when malformed. */
bool parse_jnt(const uint8_t *data, size_t size, JntFile &out);

/* Assigns parent indices in joints[] for the skin joints (Array C entries).
 *   skin_joint_nodes  for each skin joint k (0..lex_joint_count-1), its index in joints[] (or -1). */
void apply_jnt_parents(const JntFile &jnt, const std::vector<int32_t> &skin_joint_nodes,
                       std::vector<zgc::GltfJoint> &joints);

/* Evaluates every compatible entry of a .fpk (or standalone FCV) animation pack against jnt and
 * appends baked GltfAnimations to out_animations. */
void append_fpk_animations(const JntFile &jnt, const uint8_t *fpk_data, size_t fpk_size,
                           const std::string &name_prefix, const std::vector<int32_t> &skin_joint_nodes,
                           const std::vector<zgc::GltfJoint> &joints,
                           std::vector<zgc::GltfAnimation> &out_animations);

} // namespace x1

#endif
