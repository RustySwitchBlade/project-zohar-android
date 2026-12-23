/* Skeleton hierarchy (.xhr / TiHrcData) and keyframe animation packs (.xap, .fap / XAC) shared by
 * Episode II and Episode III. Used by the glTF model exporters to reconstruct the real joint
 * parent-child tree and bake animations into the exported glTF. */
#ifndef ZOHAR_ZGC_XHR_H
#define ZOHAR_ZGC_XHR_H

#include "engine/zgc_model_gltf.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zgc {

enum class XhrLayout {
    X2, /* 2 locators at +0x70, 0x50-byte joints at +0xF0, 0xB0-byte dynamics */
    X3, /* 1 locator at +0x70, 0x60-byte joints at +0xB0, 0xD0-byte dynamics */
};

enum class XhrNodeKind : uint8_t {
    Locator,
    Joint,
    Joint2,
    Joint3,
    Skip,
    Dynamics,
    Static,
};

struct XhrNode {
    XhrNodeKind kind = XhrNodeKind::Joint;
    int32_t parent = -1;
    uint32_t limit_flags = 0;
    int32_t flags = 0;
    float translation[3] = {0, 0, 0};
    float orient[3] = {0, 0, 0};
    float rotation[3] = {0, 0, 0};
    float scale[3] = {1, 1, 1};
    float rotation_scale = 1.0f;
    float limit[6] = {};
};

struct XhrFile {
    XhrLayout layout = XhrLayout::X2;
    float version = 0.0f;
    uint32_t transform_count = 0;
    uint32_t locator_count = 0;
    uint32_t joint_count = 0;  /* total count including locators, as stored in header */
    uint32_t joint2_count = 0;
    uint32_t joint3_count = 0;
    uint32_t skip_count = 0;
    uint32_t dynamics_count = 0;
    uint32_t static_count = 0;
    int32_t flags = 0;
    std::vector<XhrNode> nodes;
};

/* Parses a .xhr binary into XhrFile. Returns false if the header or tables are malformed. */
bool parse_xhr(const uint8_t *data, size_t size, XhrLayout layout, XhrFile &out);

/* Assigns parent indices in joints[] for the pxy_joint_count skin joints starting at
 * first_joint_index in joints[]. In both Episode II and III, PXY joint k corresponds to
 * XHR node k + 2. */
void apply_xhr_parents(const XhrFile &xhr, uint32_t pxy_joint_count, int32_t first_joint_index,
                       std::vector<GltfJoint> &joints);

/* Evaluates every valid entry of a .xap (OffsetTable of XAC clips) or .fap (face_anim = true)
 * against xhr and appends baked GltfAnimations to out_animations.
 *   name_prefix        label prefix for clips ("motion", "battle", etc.)
 *   first_joint_index  index of PXY joint 0 inside joints[]
 *   pxy_joint_count    number of PXY joints (mapped to XHR nodes 2 .. 2 + pxy_joint_count - 1) */
void append_xap_animations(const XhrFile &xhr, const uint8_t *xap_data, size_t xap_size,
                           const std::string &name_prefix, bool face_anim, uint32_t pxy_joint_count,
                           int32_t first_joint_index, const std::vector<GltfJoint> &joints,
                           std::vector<GltfAnimation> &out_animations);

} // namespace zgc

#endif
