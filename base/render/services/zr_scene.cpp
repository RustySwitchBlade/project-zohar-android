/* The scene renderer: readers of the model and texture set twins, and the vertex stage of
 * the model library's program families, see zr_scene.h.
 *
 * The twin layouts read here are the ones the converters document (engine/zgc_model_twin.h,
 * engine/zgc_texture_twin.h): a model twin "ZMD1" of version 2, or of version 3, 4 or 5 with
 * its longer material record, and a texture set twin "ZTX1" of version 1. All values are
 * little-endian.
 *
 * What the vertex stage computes follows the description of the original's vertex programs:
 * one multiplication by the block's clip matrix, a clip test of x, y and z against w, the
 * divide, scale and offset, the conversion to fixed point by truncation, texture coordinates
 * with the UV scroll, the fog value from Q, and the color of the lighting variant with its
 * clamps. A triangle is dropped whole when one of its three vertices fails the clip test.
 *
 * The arithmetic of each step is that of the original's programs, read from them. Where the
 * port differs, the comment of the step says how. */
#include "zohar/zr_phone.h"
#include "zohar/zr_scene.h"
#include "zohar/zr_views.h"

#include "zr_effects_internal.h"
#include "zr_scene_history.h"
#include "zr_step_scan.h"
#include "zr_contact.h"
#include "zr_picture.h"
#include "zr_replace.h"
#include "zr_shadow.h"
#include "zr_views_internal.h"
#include "zr_vstage.h"

#include "zohar/zlog.h"
#include "zohar/zrt.h"

#include <algorithm>
#include <unordered_set>
#include <array>
#include <atomic>
#include <bit>
#include <cfenv>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <imgui.h>

static_assert(std::endian::native == std::endian::little, "the twin readers assume a little-endian host");

namespace {

/* ---- Twin layouts ---- */

const uint32_t kModelMagic = 0x31444D5Au; /* "ZMD1" */
const uint32_t kModelVersion = 2;         /* Episode I's twins */
const uint32_t kModelVersionExtended = 3; /* with the longer material record */
const uint32_t kModelVersionScroll = 4;   /* with the scroll in the material record */
const uint32_t kModelVersionFade = 5;     /* with the distance fade and the opacity track */
const uint32_t kModelVersionLevels = 6;   /* with the whole TEX1 values */
const uint32_t kModelVersionEmboss = 7;   /* with the section of the emboss vectors */
const size_t kModelHeaderSize = 0x108;
const size_t kModelHeaderSizeEmboss = 0x110;
const size_t kModelBlockSize = 0x148;
const size_t kModelRunSize = 12;
const size_t kModelMaterialSize = 0x100;
const size_t kModelMaterialSizeExtended = 0x140;
const size_t kModelMaterialSizeScroll = 0x150;
const size_t kModelMaterialSizeFade = 0x160;
const size_t kModelBindingSize = 24;
const uint32_t kModelSections = 17; /* 16 before version 7 */
const uint32_t kNone = 0xFFFFFFFFu;

/* Sections of a model twin, in the order of its table, and the size of an element. */
enum {
    kSecBlocks,
    kSecRuns,
    kSecMaterials,
    kSecMatrices,
    kSecPositions,
    kSecTexT,
    kSecNormals,
    kSecFloatColors,
    kSecByteColors,
    kSecNormalIndices,
    kSecFaceNormals,
    kSecJointIndices,
    kSecJointWeights,
    kSecMorph,
    kSecBindings,
    kSecBindingImages,
    kSecEmbossVectors /* three vectors of three floats per vertex of the twin, or none */
};
const size_t kSectionElement[kModelSections] = {
    kModelBlockSize, kModelRunSize, kModelMaterialSize, 64, 16, 4, 12, 16, 4, 1, 12, 4, 16, 16, kModelBindingSize, 8,
    36};

const uint32_t kTextureMagic = 0x3158545Au; /* "ZTX1" */
const uint32_t kTextureVersion = 1;
const uint32_t kTextureVersionLevels = 2; /* with the smaller levels of the images */
const uint32_t kTextureMaxLevels = 6;
const size_t kTextureHeaderSize = 32;
const size_t kTextureRecordSize = 48;
const uint32_t kTextureFormatRgba = 3;

/* Wrap modes of a texture window. */
enum { kWrapRepeat = 0, kWrapClamp = 1, kWrapRegionClamp = 2, kWrapRegionRepeat = 3 };

uint32_t get_u16(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8;
}
uint32_t get_u32(const uint8_t *p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
uint64_t get_u64(const uint8_t *p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}
float get_f32(const uint8_t *p) {
    float v;
    std::memcpy(&v, p, 4);
    return v;
}

int log_channel() {
    static const int channel = zlog_channel("render.scene");
    return channel;
}

void key_text(const uint8_t key[16], char out[33]) {
    for (int i = 0; i < 16; i++)
        std::snprintf(out + i * 2, 3, "%02x", key[i]);
}

/* A texture window as a material states it. */
struct Window {
    uint32_t mode = 0, image = kNone;
    uint32_t base_block = 0, buffer_width = 0, pixel_format = 0, palette_block = kNone;
    uint32_t log2_width = 0, log2_height = 0, wrap_s = 0, wrap_t = 0;
    uint32_t x = 0, y = 0, width = 0, height = 0;
    uint32_t filter = 0, alpha_from_texture = 0, function = 0;
    uint32_t filter_upper = 0; /* the upper word of TEX1 (version 6): K in bits 0 to 11 */
};

struct Material {
    Window texture, reflection;
    uint32_t flags = 0;
    float color[4] = {}, specular[4] = {};
    float specular_exponent = 0, alpha_scale = 0;
    /* From the longer record of a twin of version 3, zero otherwise: the material kind that
     * selects the routine of the vertex program, the material's blend register, its texture
     * window (u offset, u scale, v offset, v scale) and the materials that hold the frames of
     * its texture animation. */
    uint32_t kind = 0, blend = 0;
    float window[4] = {};
    uint32_t frame_first = 0, frame_count = 0;
    /* Also of version 3: the blend register of the second layer with its fixed value, and the
     * value beside the material's flags. */
    uint32_t blend_second = 0;
    float blend_second_fix = 0, value1 = 0;
    /* Of version 4: the places of the scroll values in the model's table of track values and their
     * factors (ZrModelMaterialInfo.scroll_slot and scroll_scale). */
    uint32_t scroll_slot[4] = {};
    float scroll_scale[4] = {};
    /* Of version 5: the distance fade and the place of the opacity's track value
     * (ZrModelMaterialInfo.fade_start, fade_range and opacity_slot). */
    float fade_start = 0, fade_range = 0;
    uint32_t opacity_slot = 0xFF;
    /* The console's vertex-format word of the material (0 in twins without it). */
    uint32_t vertex_format = 0;
};

struct Run {
    uint32_t material, first_vertex, vertex_count;
};

struct Block {
    /* Tight local AABB of all vertices in this block that reference a given bone index. */
    struct BoneBound {
        uint16_t bone = 0;
        float min[3] = {0, 0, 0};
        float max[3] = {0, 0, 0};
    };
    ZrModelBlockInfo info = {};
    uint32_t first_vertex = 0;
    uint32_t first[8] = {}; /* where the block starts in the sections 6 to 13 */
    uint32_t layout = 0;    /* the vertex layout word: kLayoutShapeBlend says the strips ask for the blend */
    uint32_t morph_quadwords = 0;
    uint8_t shape_bytes[4] = {}; /* parameter, mode, weight and target kind */
    /* Exact conservative vertex-derived bounds for frustum culling (computed in parse_model). */
    float local_min[3] = {0, 0, 0};
    float local_max[3] = {0, 0, 0};
    bool bounds_valid = false;
    bool skin_bounds_valid = false;
    bool animates = false; /* a run shows a material with a texture animation (computed in parse_model) */
    uint32_t skin_max_bone = 0;
    float skin_weight_slack = 0.0f;
    std::vector<BoneBound> skin_bones;
};

const uint32_t kLayoutShapeBlend = 0x400;
/* The target kind that blends colors. Every other kind blends positions and normals. */
const uint8_t kShapeColors = 2;
/* Material flag of the map vertex layout. */
const uint32_t kMaterialMapLayout = 0x10;
/* The map program's move of the screen depth for a material with bit 0x1 of its vertex-format word. */
const float kMapDepthOffset = 4.0f;

struct Binding {
    uint8_t key[16];
    uint32_t pairing;
    const uint8_t *images; /* 8 bytes per material */
};

/* The images of the materials for one bound texture set. */
struct BoundSet {
    uint64_t serial = 0;
    std::vector<uint32_t> images; /* 2 per material: main and reflection window */
    int missing = 0;
};

/* Where a twin's bytes come from. */
struct TwinBytes {
    ZfsSystem *fs = nullptr;
    const void *mapped = nullptr; /* from zfs_twin_open */
    std::vector<uint32_t> owned;  /* a copy, aligned for float access */
    const uint8_t *data = nullptr;
    size_t size = 0;

    void release() {
        if (mapped)
            zfs_twin_release(fs, mapped);
        mapped = nullptr;
        data = nullptr;
        std::vector<uint32_t>().swap(owned);
    }
    void copy(const void *bytes, size_t count) {
        owned.assign((count + 3) / 4, 0);
        if (count != 0)
            std::memcpy(owned.data(), bytes, count);
        data = reinterpret_cast<const uint8_t *>(owned.data());
        size = count;
    }
    /* Takes data from zfs_twin_open. Data that is not aligned for floats is copied. */
    void take(ZfsSystem *system, const void *bytes, size_t count) {
        if (reinterpret_cast<uintptr_t>(bytes) % 4 != 0) {
            copy(bytes, count);
            zfs_twin_release(system, bytes);
            return;
        }
        fs = system;
        mapped = bytes;
        data = static_cast<const uint8_t *>(bytes);
        size = count;
    }
};

std::atomic<uint64_t> next_set_serial{1};

/* The set-up of the items drawn of a model's blocks, kept for the next pictures (prepared_item). */
struct PreparedModel;

/* A block's arrays in the card's model arena (zr_vstage.h): word offsets, zr_vstage::kNone for
 * an array the block lacks. */
struct CardBlock {
    int state = 0; /* 0 not decided, 1 on the card, 2 on the processor */
    int kept = 0;  /* ZR_ITEM_STAGE_ of the decision */
    uint64_t offset = 0, words = 0;
    uint32_t record = 0; /* the block record (zr_vstage::kBlockWords) in front of the arrays */
    uint32_t positions = 0, tex_t = 0, normals = zr_vstage::kNone, colors = 0;
    uint32_t color_kind = 0; /* 0 none, 1 floats, 2 bytes, 3 signed bytes */
    uint32_t face_normals = zr_vstage::kNone;
    uint32_t joint_indices = zr_vstage::kNone, joint_weights = zr_vstage::kNone, morph = zr_vstage::kNone;
    uint32_t morph_quadwords = 0;
    uint32_t normal_indices = zr_vstage::kNone; /* a byte address */
    uint32_t emboss = zr_vstage::kNone;         /* the emboss vectors, 9 words per vertex */
    uint32_t max_joint = 0; /* the highest joint index of the block's vertices, 0xFF entries left out */
};

} // namespace

struct ZrTextureSet {
    struct Image {
        uint32_t width, height;
        uint64_t offset;
        uint32_t base_block, buffer_width, pixel_format, x, y, palette_block;
        uint32_t levels; /* the smaller levels after the pixels */
        ZrImage *image;
        bool generated; /* the image has the levels zr_texture_levels_generate made (video.mipmaps) */
    };
    ZrContext *context = nullptr;
    /* The twin's bytes, needed to make the images and, under video.mipmaps "scenery", their levels.
     * A set opened from the file system releases them once every image is made and nothing more
     * needs them (release_made_set): the pixels are on the card. fs and source_key read them again
     * for levels asked for afterwards. */
    TwinBytes bytes;
    ZfsSystem *fs = nullptr;
    uint8_t source_key[16] = {};
    uint32_t made = 0; /* images made */
    uint64_t last_use_frame = 0; /* submitted frame when bytes were last opened or read */
    uint8_t key[16] = {};
    uint64_t serial = 0;
    std::vector<Image> images;
    /* The game path of the file the twin belongs to (zr_texture_set_open_path, zr_texture_set_set_path),
     * empty when it is not known: the images are then neither replaced nor dumped. */
    std::string path;
};

struct ZrModel {
    ZrContext *context = nullptr;
    TwinBytes bytes;
    uint32_t version = 0;
    ZrModelInfo info = {};
    std::vector<Block> blocks;
    std::vector<Run> runs;
    std::vector<Material> materials;
    std::vector<Binding> bindings;
    const uint8_t *section[kModelSections] = {};
    uint32_t section_count[kModelSections] = {};
    std::vector<BoundSet> bound;
    /* Where the blocks' arrays are in the card's model arena, by block, once a block is drawn
     * with the stage on the card. They are released with the model. */
    std::vector<CardBlock> card;
    /* Where each block's arrays are in the shadow casters' arena (zr_shadow::Arena), once a block
     * casts a shadow: valid while generation is the arena's. Per run, the first of its triangles'
     * indices after the block's first, and their count. */
    struct ShadowBlock {
        uint64_t generation = 0;
        uint32_t base_vertex = 0, first_index = 0;
        std::vector<uint32_t> run_first, run_count;
    };
    std::vector<ShadowBlock> shadow;
    /* The lowest and highest vertex color alpha of each run, two per run, once a strip of the
     * run is drawn from the card's output (card_run_alpha). */
    std::vector<float> run_alpha;
    /* The set-up of the items drawn of each block (prepared_item), freed with the model. */
    PreparedModel *prepared = nullptr;
};

namespace {

/* Episode I LEX map layout flag (0x10): PXY twins (version >= kModelVersionExtended) use 0x10 for face vectors. */
inline bool map_layout_block(const ZrModel &model, const Block &block) {
    return model.version == kModelVersion && (block.info.material_flags & kMaterialMapLayout) != 0;
}

/* ---- Reading twins ---- */

/* The 16-byte content key that the entry "twin:<path>" of a game path holds. */
bool twin_key_of_path(ZfsSystem *fs, const char *game_path, uint8_t key[16]) {
    char name[320];
    std::snprintf(name, sizeof(name), "twin:%s", game_path);
    ZfsFile *file = zfs_open(fs, name);
    if (!file) {
        zlog_write(log_channel(), ZLOG_ERROR, "no entry '%s': the render pack is missing or older than the game", name);
        return false;
    }
    bool ok = zfs_size(file) == 16 && zfs_read(file, 0, key, 16) == Z_OK;
    zfs_close(file);
    if (!ok)
        zlog_write(log_channel(), ZLOG_ERROR, "the entry '%s' does not hold a content key", name);
    return ok;
}

bool open_twin_by_key(ZfsSystem *fs, const uint8_t key[16], TwinBytes &bytes, const char *what) {
    const void *data = nullptr;
    size_t size = 0;
    int result = zfs_twin_open(fs, key, &data, &size);
    if (result != Z_OK) {
        char text[33];
        key_text(key, text);
        zlog_write(log_channel(), ZLOG_ERROR, "the %s twin %s cannot be read (%d)", what, text, result);
        return false;
    }
    bytes.take(fs, data, size);
    return true;
}

void read_window(const uint8_t *p, Window &w) {
    w.mode = get_u32(p + 0);
    w.image = get_u32(p + 4);
    w.base_block = get_u32(p + 8);
    w.buffer_width = get_u32(p + 12);
    w.pixel_format = get_u32(p + 16);
    w.palette_block = get_u32(p + 20);
    w.log2_width = get_u32(p + 24);
    w.log2_height = get_u32(p + 28);
    w.wrap_s = get_u32(p + 32);
    w.wrap_t = get_u32(p + 36);
    w.x = get_u32(p + 56);
    w.y = get_u32(p + 60);
    w.width = get_u32(p + 64);
    w.height = get_u32(p + 68);
    w.filter = get_u32(p + 72);
    w.alpha_from_texture = get_u32(p + 76);
    w.function = get_u32(p + 80);
}

void copy_name(char out[33], const uint8_t *in) {
    std::memcpy(out, in, 32);
    out[32] = 0;
}

/* Reads and checks a model twin. False with the reason in error when it is refused. */
bool parse_model(ZrModel &m, const char *&error) {
    const uint8_t *d = m.bytes.data;
    size_t size = m.bytes.size;
    if (size < kModelHeaderSize || get_u32(d) != kModelMagic) {
        error = "it is not a model twin";
        return false;
    }
    const uint32_t version = get_u32(d + 4);
    const size_t material_size = version >= kModelVersionFade ? kModelMaterialSizeFade
                                 : version == kModelVersionScroll   ? kModelMaterialSizeScroll
                                 : version == kModelVersionExtended ? kModelMaterialSizeExtended
                                                                    : kModelMaterialSize;
    if (version != kModelVersion && version != kModelVersionExtended && version != kModelVersionScroll &&
        version != kModelVersionFade && version != kModelVersionLevels && version != kModelVersionEmboss) {
        error = "its version is not the one this renderer reads";
        return false;
    }
    const uint32_t sections = version >= kModelVersionEmboss ? kModelSections : kModelSections - 1;
    if (size < (version >= kModelVersionEmboss ? kModelHeaderSizeEmboss : kModelHeaderSize)) {
        error = "it is shorter than its header";
        return false;
    }
    if (get_u32(d + 0x18) != size) {
        error = "its size field does not match its data";
        return false;
    }
    m.version = version;
    std::memcpy(m.info.key, d + 8, 16);
    m.info.block_count = get_u32(d + 0x1C);
    m.info.run_count = get_u32(d + 0x20);
    m.info.material_count = get_u32(d + 0x24);
    m.info.vertex_count = get_u32(d + 0x28);
    m.info.part_count = get_u32(d + 0x2C);
    m.info.joint_count = get_u32(d + 0x30);
    m.info.flags = get_u32(d + 0x34);
    std::memcpy(m.info.box_max, d + 0x38, 16);
    std::memcpy(m.info.box_min, d + 0x48, 16);
    std::memcpy(m.info.sphere, d + 0x58, 16);
    copy_name(m.info.name, d + 0x68);
    for (uint32_t i = 0; i < sections; i++) {
        uint64_t offset = get_u32(d + 0x88 + i * 8);
        uint64_t count = get_u32(d + 0x88 + i * 8 + 4);
        uint64_t element = i == kSecMaterials ? material_size : kSectionElement[i];
        if (offset % 4 != 0 || offset > size || count * element > size - offset) {
            error = "a section reaches outside the twin";
            return false;
        }
        m.section[i] = d + offset;
        m.section_count[i] = static_cast<uint32_t>(count);
    }
    const uint32_t vertices = m.info.vertex_count;
    if (m.section_count[kSecBlocks] != m.info.block_count || m.section_count[kSecRuns] != m.info.run_count ||
        m.section_count[kSecMaterials] != m.info.material_count || m.section_count[kSecPositions] != vertices ||
        m.section_count[kSecTexT] != vertices ||
        (m.section_count[kSecEmbossVectors] != 0 && m.section_count[kSecEmbossVectors] != vertices) ||
        m.section_count[kSecMatrices] != (static_cast<uint64_t>(m.info.part_count) + m.info.joint_count) * 2) {
        error = "its section counts do not match its header";
        return false;
    }

    m.materials.resize(m.info.material_count);
    for (uint32_t i = 0; i < m.info.material_count; i++) {
        const uint8_t *p = m.section[kSecMaterials] + i * material_size;
        Material &mat = m.materials[i];
        read_window(p, mat.texture);
        read_window(p + 0x68, mat.reflection);
        mat.flags = get_u32(p + 0xD0);
        std::memcpy(mat.color, p + 0xD8, 16);
        std::memcpy(mat.specular, p + 0xE8, 16);
        mat.specular_exponent = get_f32(p + 0xF8);
        mat.alpha_scale = get_f32(p + 0xFC);
        if (version >= kModelVersionExtended) {
            mat.kind = get_u32(p + 0x100);
            mat.blend = get_u32(p + 0x104);
            mat.blend_second = get_u32(p + 0x108);
            mat.blend_second_fix = get_f32(p + 0x10C);
            std::memcpy(mat.window, p + 0x110, 16);
            mat.value1 = get_f32(p + 0x128);
            mat.frame_first = get_u32(p + 0x120);
            mat.frame_count = get_u32(p + 0x124);
            if (mat.frame_first > m.info.material_count || mat.frame_count > m.info.material_count - mat.frame_first) {
                error = "a material names frames that the twin does not have";
                return false;
            }
        }
        if (version >= kModelVersionScroll) {
            mat.scroll_scale[0] = get_f32(p + 0x134);
            mat.scroll_scale[1] = get_f32(p + 0x138);
            mat.scroll_scale[2] = get_f32(p + 0x140);
            mat.scroll_scale[3] = get_f32(p + 0x144);
            for (int k = 0; k < 4; k++)
                mat.scroll_slot[k] = p[0x13C + k];
        }
        if (version >= kModelVersionFade) {
            mat.fade_start = get_f32(p + 0x150);
            mat.fade_range = get_f32(p + 0x154);
            mat.opacity_slot = p[0x158];
            mat.vertex_format = get_u32(p + 0x15C);
        }
        if (version >= kModelVersionLevels) {
            mat.texture.filter_upper = get_u32(p + 0x148);
            mat.reflection.filter_upper = get_u32(p + 0x14C);
        }
    }

    m.runs.resize(m.info.run_count);
    for (uint32_t i = 0; i < m.info.run_count; i++) {
        const uint8_t *p = m.section[kSecRuns] + i * kModelRunSize;
        Run &run = m.runs[i];
        run.material = get_u32(p);
        run.first_vertex = get_u32(p + 4);
        run.vertex_count = get_u32(p + 8);
        if (run.material >= m.info.material_count || run.first_vertex > vertices ||
            run.vertex_count > vertices - run.first_vertex) {
            error = "a run names a material or vertices that the twin does not have";
            return false;
        }
    }

    /* The sections 6 to 13 in the order of a block's start indices, with the block's array
     * bit and the number of elements per vertex. Morph targets are counted per quadword. */
    static const struct {
        uint32_t section, bit;
    } kArrays[8] = {{kSecNormals, ZR_ARRAY_NORMALS},          {kSecFloatColors, ZR_ARRAY_FLOAT_COLORS},
                    {kSecByteColors, ZR_ARRAY_BYTE_COLORS},   {kSecNormalIndices, ZR_ARRAY_NORMAL_INDICES},
                    {kSecFaceNormals, ZR_ARRAY_FACE_NORMALS}, {kSecJointIndices, ZR_ARRAY_SKIN},
                    {kSecJointWeights, ZR_ARRAY_SKIN},        {kSecMorph, ZR_ARRAY_MORPH}};
    m.blocks.resize(m.info.block_count);
    for (uint32_t i = 0; i < m.info.block_count; i++) {
        const uint8_t *p = m.section[kSecBlocks] + i * kModelBlockSize;
        Block &b = m.blocks[i];
        ZrModelBlockInfo &o = b.info;
        copy_name(o.name, p);
        copy_name(o.material_name, p + 0x20);
        o.first_run = get_u32(p + 0x40);
        o.run_count = get_u32(p + 0x44);
        b.layout = get_u32(p + 0x48);
        o.joint_mode = get_u32(p + 0x4C);
        b.first_vertex = get_u32(p + 0x50);
        o.vertex_count = get_u32(p + 0x54);
        o.arrays = get_u32(p + 0x58);
        for (int k = 0; k < 8; k++)
            b.first[k] = get_u32(p + 0x5C + k * 4);
        uint32_t morph_quadwords = get_u32(p + 0x7C);
        b.morph_quadwords = morph_quadwords;
        std::memcpy(b.shape_bytes, p + 0x144, 4);
        o.family = get_u32(p + 0x80);
        o.point_light_family = get_u32(p + 0x84);
        o.variant = get_u32(p + 0x88);
        o.sides = get_u32(p + 0x90);
        o.flags = get_u32(p + 0x94);
        o.part_id = static_cast<int32_t>(get_u32(p + 0x98));
        o.material_flags = get_u32(p + 0x9C);
        o.matrix_index_count = get_u32(p + 0xA0);
        for (int k = 0; k < 32; k++)
            o.matrix_indices[k] = static_cast<uint16_t>(get_u16(p + 0xA4 + k * 2));
        std::memcpy(o.box_max, p + 0xF4, 16);
        std::memcpy(o.box_min, p + 0x104, 16);
        std::memcpy(o.sphere, p + 0x114, 16);
        std::memcpy(o.uv_scroll, p + 0x124, 16);
        std::memcpy(o.multiply_color, p + 0x134, 16);

        if (o.first_run > m.info.run_count || o.run_count > m.info.run_count - o.first_run ||
            b.first_vertex > vertices || o.vertex_count > vertices - b.first_vertex || o.matrix_index_count > 32) {
            error = "a block names runs or vertices that the twin does not have";
            return false;
        }
        for (uint32_t r = 0; r < o.run_count; r++) {
            const Run &run = m.runs[o.first_run + r];
            if (run.first_vertex < b.first_vertex ||
                run.first_vertex + run.vertex_count > b.first_vertex + o.vertex_count) {
                error = "a run lies outside the vertices of its block";
                return false;
            }
            if (m.materials[run.material].frame_count != 0)
                b.animates = true;
        }
        for (int k = 0; k < 8; k++) {
            if (!(o.arrays & kArrays[k].bit))
                continue;
            uint64_t per_vertex = kArrays[k].section == kSecMorph ? morph_quadwords : 1;
            if (b.first[k] == kNone || b.first[k] > m.section_count[kArrays[k].section] ||
                o.vertex_count * per_vertex > m.section_count[kArrays[k].section] - b.first[k]) {
                error = "an array of a block reaches outside its section";
                return false;
            }
        }
        o.first_material = o.run_count ? m.runs[o.first_run].material : 0;

        /* Precompute exact vertex-derived local AABB (and per-bone AABBs for convex skinned blocks)
         * for conservative frustum culling in draw_item. */
        if (o.run_count > 0 && o.vertex_count > 0) {
            const float *positions = reinterpret_cast<const float *>(m.section[kSecPositions]);
            const bool has_skin = (o.arrays & ZR_ARRAY_SKIN) && o.joint_mode != 0;
            const uint8_t *joint_indices = has_skin ? m.section[kSecJointIndices] : nullptr;
            const float *joint_weights =
                has_skin ? reinterpret_cast<const float *>(m.section[kSecJointWeights]) : nullptr;
            const uint32_t joint_limit = o.joint_mode == 1 ? 1u : o.joint_mode == 2 ? 2u : 4u;
            float lmin[3] = {FLT_MAX, FLT_MAX, FLT_MAX};
            float lmax[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
            bool bounds_ok = true;
            bool skin_ok = has_skin;
            uint32_t max_bone = 0;
            float max_slack = 0.0f;
            int bone_slot[255];
            if (skin_ok)
                std::fill_n(bone_slot, 255, -1);
            std::vector<Block::BoneBound> bone_bounds;
            uint32_t run_vertices = 0;
            for (uint32_t r = 0; r < o.run_count && bounds_ok; r++) {
                const Run &run = m.runs[o.first_run + r];
                for (uint32_t vi = run.first_vertex; vi < run.first_vertex + run.vertex_count; vi++) {
                    const float *pos = positions + static_cast<size_t>(vi) * 4ull;
                    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]) ||
                        std::fabs(pos[0]) > 1e15f || std::fabs(pos[1]) > 1e15f || std::fabs(pos[2]) > 1e15f) {
                        bounds_ok = false;
                        break;
                    }
                    run_vertices++;
                    for (int c = 0; c < 3; c++) {
                        if (pos[c] < lmin[c])
                            lmin[c] = pos[c];
                        if (pos[c] > lmax[c])
                            lmax[c] = pos[c];
                    }
                    if (!skin_ok)
                        continue;
                    const uint32_t bi = vi - b.first_vertex;
                    const uint8_t *idx_ptr = joint_indices + (static_cast<size_t>(b.first[5]) + bi) * 4ull;
                    const float *w_ptr = joint_weights + (static_cast<size_t>(b.first[6]) + bi) * 4ull;
                    float sum_w = 0.0f;
                    uint32_t active = 0;
                    for (uint32_t k = 0; k < joint_limit; k++) {
                        const uint8_t idx = idx_ptr[k];
                        if (idx == 0xFF) {
                            if (o.joint_mode == 4)
                                break;
                            continue;
                        }
                        if (idx > max_bone)
                            max_bone = idx;
                        const float w = o.joint_mode == 1 ? 1.0f : w_ptr[k];
                        if (!std::isfinite(w) || w < 0.0f || w > 1.02f) {
                            skin_ok = false;
                            break;
                        }
                        if (w == 0.0f)
                            continue;
                        int slot = bone_slot[idx];
                        if (slot < 0) {
                            if (bone_bounds.size() >= 64) {
                                skin_ok = false;
                                break;
                            }
                            slot = static_cast<int>(bone_bounds.size());
                            bone_slot[idx] = slot;
                            Block::BoneBound bb;
                            bb.bone = idx;
                            for (int c = 0; c < 3; c++)
                                bb.min[c] = bb.max[c] = pos[c];
                            bone_bounds.push_back(bb);
                        } else {
                            Block::BoneBound &bb = bone_bounds[static_cast<size_t>(slot)];
                            for (int c = 0; c < 3; c++) {
                                if (pos[c] < bb.min[c])
                                    bb.min[c] = pos[c];
                                if (pos[c] > bb.max[c])
                                    bb.max[c] = pos[c];
                            }
                        }
                        sum_w += w;
                        active++;
                    }
                    if (skin_ok) {
                        const float slack = std::fabs(sum_w - 1.0f);
                        if (active == 0 || slack > 0.02f)
                            skin_ok = false;
                        else if (slack > max_slack)
                            max_slack = slack;
                    }
                }
            }
            if (bounds_ok && run_vertices > 0) {
                for (int c = 0; c < 3; c++) {
                    b.local_min[c] = lmin[c];
                    b.local_max[c] = lmax[c];
                }
                b.bounds_valid = true;
                if (skin_ok && !bone_bounds.empty()) {
                    b.skin_bones = std::move(bone_bounds);
                    b.skin_max_bone = max_bone;
                    b.skin_weight_slack = max_slack;
                    b.skin_bounds_valid = true;
                }
            }
        }
    }

    m.bindings.resize(m.section_count[kSecBindings]);
    for (size_t i = 0; i < m.bindings.size(); i++) {
        const uint8_t *p = m.section[kSecBindings] + i * kModelBindingSize;
        Binding &binding = m.bindings[i];
        std::memcpy(binding.key, p, 16);
        binding.pairing = get_u32(p + 16);
        uint64_t first = get_u32(p + 20);
        if (first > m.section_count[kSecBindingImages] ||
            m.info.material_count > m.section_count[kSecBindingImages] - first) {
            error = "a binding reaches outside the binding images";
            return false;
        }
        binding.images = m.section[kSecBindingImages] + first * 8;
    }
    m.info.binding_count = static_cast<uint32_t>(m.bindings.size());
    return true;
}

ZrModel *finish_model(ZrModel *m) {
    const char *error = "";
    if (!parse_model(*m, error)) {
        zlog_write(log_channel(), ZLOG_ERROR, "a model twin of %zu bytes was refused: %s", m->bytes.size, error);
        m->bytes.release();
        delete m;
        return nullptr;
    }
    return m;
}

bool parse_texture_set(ZrTextureSet &s, const char *&error) {
    const uint8_t *d = s.bytes.data;
    size_t size = s.bytes.size;
    if (size < kTextureHeaderSize || get_u32(d) != kTextureMagic) {
        error = "it is not a texture set twin";
        return false;
    }
    const uint32_t version = get_u32(d + 4);
    if (version != kTextureVersion && version != kTextureVersionLevels) {
        error = "its version is not the one this renderer reads";
        return false;
    }
    if (get_u32(d + 24) != size) {
        error = "its size field does not match its data";
        return false;
    }
    std::memcpy(s.key, d + 8, 16);
    uint64_t count = get_u32(d + 28);
    if (count * kTextureRecordSize > size - kTextureHeaderSize) {
        error = "its image records reach outside the twin";
        return false;
    }
    s.images.resize(count);
    for (uint64_t i = 0; i < count; i++) {
        const uint8_t *p = d + kTextureHeaderSize + i * kTextureRecordSize;
        ZrTextureSet::Image &image = s.images[i];
        image.width = get_u16(p);
        image.height = get_u16(p + 2);
        image.offset = get_u64(p + 16);
        image.base_block = get_u32(p + 32);
        image.buffer_width = get_u16(p + 36);
        image.pixel_format = get_u16(p + 38);
        image.x = get_u16(p + 40);
        image.y = get_u16(p + 42);
        image.palette_block = get_u32(p + 44);
        image.levels = version == kTextureVersionLevels ? get_u32(p + 8) : 0;
        image.image = nullptr;
        image.generated = false;
        /* The pixels of the image and of its smaller levels. */
        uint64_t bytes = 0;
        for (uint32_t level = 0; level <= image.levels && image.levels <= kTextureMaxLevels; level++)
            bytes += static_cast<uint64_t>(std::max(image.width >> level, 1u)) * std::max(image.height >> level, 1u) * 4;
        if (get_u32(p + 4) != kTextureFormatRgba || image.width == 0 || image.height == 0 ||
            image.levels > kTextureMaxLevels || image.offset > size || bytes > size - image.offset) {
            error = "an image has a format or pixels that this renderer does not read";
            return false;
        }
    }
    return true;
}

ZrTextureSet *finish_texture_set(ZrTextureSet *s) {
    const char *error = "";
    if (!parse_texture_set(*s, error)) {
        zlog_write(log_channel(), ZLOG_ERROR, "a texture set twin of %zu bytes was refused: %s", s->bytes.size, error);
        s->bytes.release();
        delete s;
        return nullptr;
    }
    s->serial = next_set_serial.fetch_add(1);
    return s;
}

/* The image of a set that was read from this window, or kNone. */
uint32_t find_window(const ZrTextureSet &set, const Window &w) {
    for (size_t i = 0; i < set.images.size(); i++) {
        const ZrTextureSet::Image &image = set.images[i];
        if (image.base_block == w.base_block && image.buffer_width == w.buffer_width &&
            image.pixel_format == w.pixel_format && image.palette_block == w.palette_block && image.x == w.x &&
            image.y == w.y && image.width == w.width && image.height == w.height)
            return static_cast<uint32_t>(i);
    }
    return kNone;
}

/* The images of a model's materials for a set, resolved on first use. */
const BoundSet *bound_set(ZrModel *model, ZrTextureSet *set) {
    for (const BoundSet &b : model->bound)
        if (b.serial == set->serial)
            return &b;
    BoundSet bound;
    bound.serial = set->serial;
    bound.images.assign(model->materials.size() * 2, kNone);
    const Binding *binding = nullptr;
    for (const Binding &candidate : model->bindings)
        if (std::memcmp(candidate.key, set->key, 16) == 0) {
            binding = &candidate;
            break;
        }
    uint32_t wanted = 0;
    for (size_t i = 0; i < model->materials.size(); i++) {
        const Window *windows[2] = {&model->materials[i].texture, &model->materials[i].reflection};
        for (int k = 0; k < 2; k++) {
            if (windows[k]->mode == 0)
                continue;
            wanted++;
            uint32_t image = binding ? get_u32(binding->images + i * 8 + k * 4) : find_window(*set, *windows[k]);
            if (image != kNone && image >= set->images.size())
                image = kNone;
            bound.images[i * 2 + k] = image;
            if (image == kNone)
                bound.missing++;
        }
    }
    if (!binding) {
        char model_key[33], set_key[33];
        key_text(model->info.key, model_key);
        key_text(set->key, set_key);
        zlog_write(log_channel(), ZLOG_WARN,
                   "model '%s' (%s) is drawn with texture set %s, which is none of the %zu sets its twin was "
                   "resolved against: %u of %u texture windows were found in the set by their values",
                   model->info.name, model_key, set_key, model->bindings.size(), wanted - bound.missing, wanted);
    }
    /* Sets closed since their binding leave entries behind. They are few and small. */
    model->bound.push_back(std::move(bound));
    return &model->bound.back();
}

/* ---- The scene of a frame ---- */

/* The texture options of each context (video.mipmaps, video.anisotropy). */
struct LevelOptions {
    std::atomic<int> mipmaps{ZR_MIPMAPS_ORIGINAL}, anisotropy{1};
};
LevelOptions &level_options(ZrContext *c) {
    static std::mutex mutex;
    static std::map<ZrContext *, std::unique_ptr<LevelOptions>> options;
    std::lock_guard<std::mutex> lock(mutex);
    std::unique_ptr<LevelOptions> &o = options[c];
    if (!o)
        o = std::make_unique<LevelOptions>();
    return *o;
}

struct Scene {
    bool view_open = false;
    ZrViewParams view = {};
    bool view_continues = false; /* the open view's camera follows on from the frame before */
    ZrSceneStats stats = {};
    std::vector<ZrSceneItemRecord> records;
    std::vector<ZrSceneLightSet> light_sets; /* zr_scene_add_light_set */
    std::vector<ZrSceneViewDepth> view_depths; /* zr_scene_last_views */
    /* Work arrays of the vertex stage, kept between runs. */
    std::vector<float> blend;     /* blended shape values, 4 per value */
    std::vector<float> positions; /* x, y, z, s after the shape blend and the joints */
    std::vector<float> normals;   /* 3 per vertex after the same */
    std::vector<float> point_normals; /* the same before they are brought to length 1 */
    std::vector<float> tex_t;
    std::vector<float> colors; /* blended vertex colors, 4 per vertex */
    std::vector<Zr2dVertex> strip, second;
    std::vector<float> xyz; /* final device positions (x, y, z), 3 per vertex */
    std::vector<ZrGpuSurface> surface; /* what the extra outputs know of each vertex (stage_surface) */
    /* The positions after the shape blend and the joints with the inputs of the frame before, and
     * the positions of now with their fraction for motion computation. */
    std::vector<float> previous_blend, previous_positions, now_xy;
    std::vector<uint32_t> highlight; /* the color of the highlight strip per vertex */
    std::vector<uint8_t> clip, skip;
    std::vector<uint16_t> beyond;
    std::vector<uint32_t> triangles; /* corners of the triangles of a strip, 3 per triangle */
    /* A strip taken apart into its triangles (break_up_run). */
    std::vector<float> break_positions, break_normals, break_tex_t, break_colors;
    std::vector<uint8_t> break_bytes, break_indices;
    /* The stage on the card: the stage of this frame (ZR_VERTEX_STAGE_, taken at its start),
     * whether the comparison computes the native variant too, and the record of the open view
     * among the frame's card views. */
    int card_mode = ZR_VERTEX_STAGE_PRECISE;
    bool card_native = false;
    /* Where the lit programs are evaluated in this frame (ZR_LIGHTING_, taken at its start). */
    int lighting = ZR_LIGHTING_VERTEX;
    int mipmaps = ZR_MIPMAPS_ORIGINAL, anisotropy = 1; /* zr_scene_set_mipmaps, zr_scene_set_anisotropy */
    /* Shadows (ZR_SHADOWS_, taken at the frame's start with the map's size, the strength and the
     * softness), and the frame's shadow pass (zr_scene_shadow_begin to zr_scene_shadow_end). */
    int shadows = ZR_SHADOWS_ORIGINAL;
    int shadow_size = 2048;
    float shadow_strength = 1.0f;
    float shadow_softness = 1.0f;
    float shadow_scale = 1.0f;
    struct ShadowPass {
        bool open = false;   /* between begin and end: casters are taken */
        bool active = false; /* the frame's draws receive the shadow */
        float direction[3] = {}, right[3] = {}, up[3] = {}, forward[3] = {};
        /* The view's axis away from the camera with minus its product with the camera's position, and
         * the depth where the shadows end. */
        float view[4] = {}, distance = 0;
        /* How far toward the light a caster may stand in front of its cascade (the world's scale). */
        float reach = 0;
        /* The key light of the pass's light set (ZrSceneLightSet.key_light): the light whose share a
         * lit surface in the shadow loses when its item's lights are its own (the six-light program). */
        int key_light = -1;
        /* The casters' objects (ZrDrawItem.owner) in the order they first cast: the number the map
         * holds for an object is its place here plus 1. */
        std::vector<uint32_t> owners;
        /* The box around the spheres of each object's casting blocks (minimum x, y, z, maximum x, y,
         * z), by the object's number less 1: its size sets how far its shadow reaches. */
        std::vector<std::array<float, 6>> owner_bounds;
        int count = 0;
        struct Cascade {
            float radius = 0, x = 0, y = 0, z = 0; /* the centre in the light's axes, x and y in whole texels */
            float nearest = 0;                     /* the light's side of the nearest caster */
            bool has_casters = false;
            float caster_min_x = 0, caster_max_x = 0, caster_min_y = 0, caster_max_y = 0, caster_min_z = 0;
            /* Takes the sphere of a caster in, in the light's axes. */
            void take(float cx, float cy, float cz, float r) {
                nearest = std::min(nearest, cz - r);
                caster_min_x = has_casters ? std::min(caster_min_x, cx - r) : cx - r;
                caster_max_x = has_casters ? std::max(caster_max_x, cx + r) : cx + r;
                caster_min_y = has_casters ? std::min(caster_min_y, cy - r) : cy - r;
                caster_max_y = has_casters ? std::max(caster_max_y, cy + r) : cy + r;
                caster_min_z = has_casters ? std::min(caster_min_z, cz - r) : cz - r;
                has_casters = true;
            }
        } cascade[zr_shadow::kCascades];
        /* The casters taken, for zr_scene_shadow_end to leave out where they are never looked up (trim): the sphere in
         * the light's axes, its height in the world, the object's number, the cascades it was drawn into, and its draws:
         * ranges of them for each cascade from first on. */
        struct Caster {
            float x, y, z, r, height;
            uint32_t owner;
            int mask;
            uint32_t first, ranges;
        };
        std::vector<Caster> casters;
        bool trim = false;
        float side_reach[zr_shadow::kCascades] = {}; /* how far beside a caster's outline its shadow reaches */
        std::unordered_set<uint64_t> receiver_seen;
        struct ShadowRange {
            uint32_t first, count;
            ZrImage *image;
            int sampler;
            uint8_t alpha_test;
            uint8_t alpha_ref;
            float window[4];
        };
        std::vector<ShadowRange> scratch_ranges;
        zr_shadow::Frame *out = nullptr;
    } shadow;
    int32_t card_view = -1;
    /* The frame's card serial when the card counts its triangles (0: it does not), the card's
     * context, the record of each card item (zr_vstage::kNone beyond the record limit), and the
     * frame's place among all frames. */
    uint64_t card_serial = 0;
    zr_vstage::Context *card_context = nullptr;
    std::vector<uint32_t> card_item_records;
    uint64_t sequence = 0;
    uint64_t logic = 0; /* the logic frames counted when the frame began (zrt_clock_frame_count) */
    bool debug_stats = false;
    bool collect_records = false;
    bool want_motion = false;
};

/* -1 auto (follows zr_gpu_pass_timing_state(): on until pass timing is turned off), 0 off, 1 on. */
std::atomic<int> g_scene_debug_stats{-1};

/* The items of the newest complete frame, for the inspector, and the scenes of freed frames,
 * kept with their work arrays for the next frames. */
struct LastFrame {
    std::mutex mutex;
    std::vector<ZrSceneItemRecord> records;
    std::vector<ZrSceneLightSet> light_sets;
    std::vector<ZrSceneViewDepth> views;
    ZrSceneStats stats = {};
    uint64_t sequence = 0;
    std::vector<Scene *> spare;
};
LastFrame last_frame;
const size_t kSpareScenes = 2; /* a frame being drawn and one waiting */
std::atomic<uint64_t> frame_sequence{0};

/* Completes a frame's records and counters with the card's counts of its items, and makes it the
 * last frame unless a newer one is already. */
void publish(zr_vstage::Deferred &d) {
    if (d.state == 1) {
        for (size_t k = 0; k < d.item_records.size() && (k + 1) * zr_vstage::kCounterWords <= d.counts.size(); k++) {
            const uint32_t *count = &d.counts[k * zr_vstage::kCounterWords];
            d.stats.triangles_out += count[0];
            d.stats.triangles_rejected += count[1];
            d.stats.triangles_culled += count[2];
            const uint32_t at = d.item_records[k];
            if (at == zr_vstage::kNone || at >= d.records.size())
                continue;
            d.records[at].triangles_out += count[0];
            if (count[0])
                d.records[at].drawn = 1;
        }
    }
    std::lock_guard<std::mutex> lock(last_frame.mutex);
    if (d.sequence < last_frame.sequence)
        return;
    last_frame.sequence = d.sequence;
    last_frame.records.swap(d.records);
    last_frame.light_sets.swap(d.light_sets);
    last_frame.views.swap(d.views);
    last_frame.stats = d.stats;
}

void publish_ready(zr_vstage::Context *vc, bool wait) {
    std::vector<zr_vstage::Deferred> ready;
    zr_vstage::collect(vc, ready, wait);
    for (zr_vstage::Deferred &d : ready)
        publish(d);
}

void destroy_scene(void *data) {
    Scene *scene = static_cast<Scene *>(data);
    zr_vstage::Deferred d;
    d.sequence = scene->sequence;
    d.records.swap(scene->records);
    d.light_sets.swap(scene->light_sets);
    d.views.swap(scene->view_depths);
    d.stats = scene->stats;
    if (scene->card_serial && scene->card_context) {
        /* The card's counts of this frame come later: the frame waits for them, and the frames
         * whose counts have come are made complete. This runs on the thread that executed the
         * frame, after its work was submitted. */
        d.serial = scene->card_serial;
        d.item_records.swap(scene->card_item_records);
        zr_vstage::defer(scene->card_context, std::move(d));
        publish_ready(scene->card_context, false);
    } else {
        if (scene->card_context)
            publish_ready(scene->card_context, false);
        d.state = 0;
        publish(d);
        /* Recycle last_frame's old vector capacities back into scene before returning it to spare. */
        scene->records.swap(d.records);
        scene->light_sets.swap(d.light_sets);
        scene->view_depths.swap(d.views);
        scene->records.clear();
        scene->light_sets.clear();
        scene->view_depths.clear();
    }
    {
        std::lock_guard<std::mutex> lock(last_frame.mutex);
        if (last_frame.spare.size() < kSpareScenes) {
            last_frame.spare.push_back(scene);
            scene = nullptr;
        }
    }
    delete scene;
}

Scene *scene_of(ZrFrame *f) {
    Scene *scene = static_cast<Scene *>(zr_frame_scene_slot(f));
    if (!scene) {
        {
            std::lock_guard<std::mutex> lock(last_frame.mutex);
            if (!last_frame.spare.empty()) {
                scene = last_frame.spare.back();
                last_frame.spare.pop_back();
            }
        }
        if (scene) {
            /* What a frame starts with. The work arrays keep their contents, which every run
             * sizes and writes before it reads them. */
            scene->view_open = false;
            scene->view = ZrViewParams{};
            scene->stats = ZrSceneStats{};
            scene->records.clear();
            scene->light_sets.clear();
            scene->view_depths.clear();
            scene->card_item_records.clear();
        } else {
            scene = new Scene();
        }
        zr_vstage::Context *card = zr_frame_vstage_context(zr_frame_context(f));
        scene->card_mode = card ? zr_vstage::active_mode(card).load() : ZR_VERTEX_STAGE_PRECISE;
        scene->card_native = card && zr_vstage::compare_native(card).load() != 0;
        scene->lighting = zr_context_lighting(zr_frame_context(f)).load();
        scene->mipmaps = level_options(zr_frame_context(f)).mipmaps.load();
        scene->anisotropy = level_options(zr_frame_context(f)).anisotropy.load();
        scene->shadows = zr_context_shadows(zr_frame_context(f)).load();
        scene->shadow_size = zr_context_shadow_size(zr_frame_context(f)).load();
        scene->shadow_strength = zr_context_shadow_strength(zr_frame_context(f)).load();
        scene->shadow_softness = zr_context_shadow_softness(zr_frame_context(f)).load();
        scene->shadow_scale = zr_context_shadow_scale(zr_frame_context(f)).load();
        scene->shadow.open = scene->shadow.active = false;
        scene->shadow.out = nullptr;
        scene->card_view = -1;
        scene->card_serial = 0;
        scene->debug_stats = zr_scene_debug_stats() != 0;
        zr_views::State *views = zr_frame_views(zr_frame_context(f));
        scene->collect_records = scene->debug_stats || (views && zr_views::level(views) == zr_views::kFrame);
        scene->want_motion = zr_frame_wants_motion(f);
        scene->card_context = card;
        scene->sequence = frame_sequence.fetch_add(1) + 1;
        scene->logic = zrt_clock_frame_count();
        zr_frame_set_scene_slot(f, scene, destroy_scene);
    }
    return scene;
}

/* Things that are reported once per family. */
enum {
    kReportFamily,
    kReportProjection,
    kReportNoBones,
    kReportBadJoint,
    kReportShapeLayout,
    kReportNoNormals,
    kReportNoView,
    kReportKinds
};
std::atomic<uint32_t> reported[kReportKinds];

const char *family_name(uint32_t family) {
    static const char *const names[ZR_FAMILY_COUNT] = {"0",       "ENV", "PLAIN",   "PROREAL",
                                                       "ADD_ENV", "ADD", "TEX_ENV", "DROP"};
    return family < ZR_FAMILY_COUNT ? names[family] : "unknown";
}

/* True the first time a kind is reported for a family. */
bool first_report(int kind, uint32_t family) {
    uint32_t bit = 1u << (family < 31 ? family : 31);
    return (reported[kind].fetch_or(bit) & bit) == 0;
}

/* a * b for row vectors: a is applied first. */
void matrix_multiply(float out[16], const float a[16], const float b[16]) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            out[i * 4 + j] = a[i * 4 + 0] * b[0 * 4 + j] + a[i * 4 + 1] * b[1 * 4 + j] + a[i * 4 + 2] * b[2 * 4 + j] +
                             a[i * 4 + 3] * b[3 * 4 + j];
}

/* The conversion of a color lane to the byte the rasteriser gets: clamped above, cut to a
 * whole number and reduced to 8 bits, so a negative value wraps as it did in the original. */
uint32_t color_byte(float value, float limit) {
    if (!(value < limit))
        value = limit; /* also takes a value that is not a number */
    if (value < -2147483520.0f)
        value = -2147483520.0f;
    return static_cast<uint32_t>(static_cast<int32_t>(value)) & 0xFFu;
}

uint8_t clamp_byte(float value) {
    if (!(value > 0.0f))
        return 0;
    return value >= 255.0f ? 255 : static_cast<uint8_t>(value);
}

inline float dot3(const float *a, const float *b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* Wide normals.
 *
 * A few retail blocks carry vertex normals whose lanes have an exponent field of all ones.
 * The console's vector unit reads such a word as a number near 2^128 (no infinity, no NaN),
 * the host cannot hold it, and the converter writes the console's value times 2^-32 in its
 * place (x1_model_twin.cpp, wide_normals): a stand-in near 2^96. The unit's arithmetic has no
 * infinity either. A result above its largest magnitude, (2 - 2^-23) 2^128, is that magnitude
 * with the sign, a product with 0 is 0, and ERLENG (the reciprocal of the length) of a vector
 * whose squares overflow gives the reciprocal of the square root of the largest magnitude,
 * about 2^-64.5, so a "normalised" wide normal is still about 2^63.5 long. Every positive
 * light term of such a normal saturates and every negative one is cut to 0.
 *
 * The host's floats overflow differently (to an infinity, then a NaN), so the color programs
 * take every vertex whose normal has a lane of 2^32 or more through ConsoleNumber: the
 * console's values in double precision, clamped to the unit's largest magnitude after each
 * operation, in the order of the programs. The rounding of the unit (toward zero, 24 bits) is
 * not kept on this path: of such a vertex only the saturation and the signs reach a color.
 * No other normal of the retail data has a lane above 16, so the ordinary path is unchanged.
 *
 * A normal whose largest lane is 2^80 or more is a stand-in and its console value is its
 * lanes times 2^32. A normal between 2^32 and 2^80 holds the console's value itself: that is
 * what the normalisation below writes for a stand-in. Joints and the shape blend are linear
 * and keep a stand-in a stand-in (only the unit's clamp of an overflowing sum is not made
 * there); no block with joints or shape targets has wide normals. */
constexpr float kWideLane = 0x1p32f;
constexpr float kStandInLane = 0x1p80f;
constexpr double kStandInScale = 0x1p32;
constexpr double kConsoleLargest = 0x1.fffffep128;

struct ConsoleNumber {
    double value;
};

inline ConsoleNumber console_number(double value) {
    return {value > kConsoleLargest ? kConsoleLargest : value < -kConsoleLargest ? -kConsoleLargest : value};
}
inline ConsoleNumber operator+(ConsoleNumber a, ConsoleNumber b) {
    return console_number(a.value + b.value);
}
inline ConsoleNumber operator*(ConsoleNumber a, ConsoleNumber b) {
    return console_number(a.value * b.value);
}
inline ConsoleNumber operator+(ConsoleNumber a, float b) {
    return console_number(a.value + b);
}
inline ConsoleNumber operator+(float a, ConsoleNumber b) {
    return console_number(a + b.value);
}
inline ConsoleNumber operator-(ConsoleNumber a, float b) {
    return console_number(a.value - b);
}
inline ConsoleNumber operator*(ConsoleNumber a, float b) {
    return console_number(a.value * b);
}
inline ConsoleNumber operator*(float a, ConsoleNumber b) {
    return console_number(a * b.value);
}
inline bool operator>(ConsoleNumber a, float b) {
    return a.value > b;
}
inline bool operator<(ConsoleNumber a, float b) {
    return a.value < b;
}

/* The number type of each path, for the literals and the conversions of the programs. */
template <typename F> F number(float value);
template <> inline float number<float>(float value) {
    return value;
}
template <> inline ConsoleNumber number<ConsoleNumber>(float value) {
    return {value};
}
inline float host_float(float value) {
    return value;
}
/* A coordinate written from a wide normal: the host's largest float where the console's is
 * beyond it. */
inline float host_float(ConsoleNumber value) {
    return value.value > FLT_MAX ? FLT_MAX : value.value < -FLT_MAX ? -FLT_MAX : static_cast<float>(value.value);
}

/* True for a normal that takes the console's arithmetic. */
inline bool wide_normal(const float *n) {
    return std::fabs(n[0]) >= kWideLane || std::fabs(n[1]) >= kWideLane || std::fabs(n[2]) >= kWideLane;
}

/* The console's value of a wide normal. */
inline void console_normal(const float *n, ConsoleNumber out[3]) {
    const bool stand_in =
        std::fabs(n[0]) >= kStandInLane || std::fabs(n[1]) >= kStandInLane || std::fabs(n[2]) >= kStandInLane;
    const double scale = stand_in ? kStandInScale : 1.0;
    for (int k = 0; k < 3; k++)
        out[k] = console_number(static_cast<double>(n[k]) * scale);
}

template <typename A, typename B> inline A dot3(const A *a, const B *b) {
    return (a[0] * b[0] + a[1] * b[1]) + a[2] * b[2];
}

/* color_byte of a lane on the console path. */
uint32_t color_byte(ConsoleNumber value, float limit) {
    if (!(value < limit))
        return color_byte(limit, limit);
    return color_byte(value.value < -2147483520.0 ? -2147483520.0f : static_cast<float>(value.value), limit);
}

/* The table of 114 unit vectors that the normal indices of map blocks select: the pole that
 * points down, seven rings of 16 at -60, -45, -30, 0, 30, 45 and 60 degrees of elevation, and
 * the pole that points up. The original's table holds these values with three decimals. */
const float *normal_table() {
    static float table[114][3];
    static std::once_flag once;
    std::call_once(once, [] {
        static const double kElevation[7] = {-60, -45, -30, 0, 30, 45, 60};
        const double kDegree = 3.14159265358979323846 / 180.0;
        auto rounded = [](double v) { return static_cast<float>(std::round(v * 1000.0) / 1000.0); };
        table[0][1] = -1.0f;
        table[113][1] = 1.0f;
        for (int ring = 0; ring < 7; ring++)
            for (int k = 0; k < 16; k++) {
                float *v = table[1 + ring * 16 + k];
                double around = std::cos(kElevation[ring] * kDegree);
                v[0] = rounded(std::sin(k * 22.5 * kDegree) * around);
                v[1] = rounded(std::sin(kElevation[ring] * kDegree));
                v[2] = rounded(std::cos(k * 22.5 * kDegree) * around);
            }
    });
    return &table[0][0];
}
const uint32_t kNormalTableSize = 114;

/* What a run needs besides its vertices. */
struct StageInput {
    const ZrViewParams *view;
    float clip_matrix[16];         /* the block's space to clip space */
    const float *positions;        /* x, y, z, s per vertex */
    const float *tex_t;            /* t per vertex */
    const float *normals;          /* 3 per vertex, or null */
    const float *point_normals;    /* the normals the point lights see when they differ, or null */
    const uint8_t *normal_indices; /* 1 per vertex into the normal table, or null */
    const float *face_normals;     /* 3 per vertex, or null */
    const float *float_colors;     /* 4 per vertex, or null */
    const uint8_t *byte_colors;    /* 4 per vertex, or null */
    bool byte_colors_signed;
    const float *alpha_fade; /* ZrDrawItem.alpha_fade, or null */
    const float *plane_drop; /* ZrDrawItem.plane_drop, or null */
    const float *facing_drop; /* ZrDrawItem.facing_drop, or null */
    float uv_scroll[2];
    float u_scale, u_offset, v_scale, v_offset; /* s and t to the coordinates of the material's image */
    float fog_params[4];
    bool fog_constant; /* the skinned families use one value per model */
    float fog_value;
    bool fog_off;
    bool no_clip_test; /* the silhouette programs draw every triangle */
    float multiply_color[4];
    float material_color[4]; /* times the multiply color, lane w is the alpha */
    const ZrLightParams *lights;
    /* The color program: the family, the variant and the sides choose it. */
    uint32_t family;
    uint32_t variant;
    bool point_lights; /* the programs of ADD and ADD_ENV */
    float alpha_limit; /* 128 in the lit programs, 110 in the silhouette */
    bool flat;         /* one color for every vertex */
    uint32_t flat_color;
    bool skinned; /* the face test takes its normals from the strip's own positions */
    uint32_t sides;
    /* Highlight and reflection. */
    float specular[3];       /* the specular color times the highlight scale */
    float specular_color[3]; /* the specular color alone */
    int squarings;     /* the highlight is squared this many times */
    bool normalize;
    float reflection_window[4];
    const float *reflection_rotation;
    float reflection_u_scale, reflection_u_offset, reflection_v_scale, reflection_v_offset;
    uint32_t reflection_color;
    /* The projected texture of the PROREAL family: the block's space to the projector's,
     * and the window. Null for the other families. */
    const float *projector;
    float projection_window[4];
    bool hard_step; /* the step instead of the light, see ZrProjectionParams */
    /* The coordinates of a copy of the picture (ZrScreenSampleParams): the window over the drawing
     * coordinates, offset and scale of u, then of v. */
    bool screen_sample;
    float screen_window[4];
    float point[3]; /* the point of the vertex colour program's point highlight (ZrMaterialProgram.point) */
    /* The block's space to the world (ZrDrawItem.world_matrix): rows 0 to 3 without lane w, and
     * the matrix of its normals (surface_matrices). */
    float world[12];
    float normal_matrix[9];
    uint64_t key; /* ZrDrawItem.key, the identity of the surface */
    /* The run is lit per pixel (ZrGpuLighting): its vertices' color before light is the vertex
     * color itself. */
    bool pixel_light;
    /* The routine of the run's material in the six-light program (ZrMaterialProgram): the program,
     * whether the strip highlight takes the vertex's fade factor, and the second strip's terms. The
     * specular factor is in specular. */
    uint32_t six_program;
    bool fade_specular;
    float second_scroll[2], second_scale[2];
    /* The fade of the alpha by the distance from the camera (ZrMaterialProgram.distance_fade): the
     * start and the range, a range of 0 for none. */
    float distance_fade[2];
    /* The emboss routine (ZR_MATERIAL_PROGRAM_EMBOSS): the vertices' emboss vectors (9 per vertex)
     * and the scale of light 0's direction in the shift. */
    const float *emboss_vectors;
    float emboss_scale;
    /* Added to the offset of the screen depth (kMapDepthOffset or 0). */
    float depth_offset;
};

/* The shape blend of the batch routines. The targets are pairs of quadwords, one pair per
 * value. The weight (at most 1) is cut to a whole number i, which moves the reading i
 * quadwords on, and its fraction f = weight - i mixes the quadword there and the next one:
 * a (1 - f) + b f. A weight of 1 thus gives the second target of the pair (times 1, plus the
 * next value's first target times 0, taken as 0 here, also past the end). The routine of the
 * map layout (the vertex color programs of PLAIN and ADD) writes x, y and z and leaves lane
 * w as the arrays had it: out holds those values on entry when lanes is 3. The other
 * routines write all four lanes. */
struct ShapeWeight {
    float f, rest;
    int64_t shift;
};

/* The weight's whole part (the shift), its fraction f and 1 - f, once per run. */
ShapeWeight shape_weight_of(float weight) {
    const float whole = static_cast<float>(static_cast<int32_t>(weight));
    const float f = weight - whole;
    return {f, 1.0f - f, static_cast<int64_t>(whole)};
}

/* bound: the number of values the targets hold when it is more than are blended (the positions of
 * a run without their normals). */
void stage_shape_blend(const float *targets, uint32_t values, float weight, int lanes, float *out, uint32_t bound = 0) {
    const ShapeWeight split = shape_weight_of(weight);
    const float f = split.f;
    const float rest = split.rest;
    const int64_t shift = split.shift;
    const int64_t quadwords = static_cast<int64_t>(bound > values ? bound : values) * 2;
    static const float kZero[4] = {0, 0, 0, 0};
    for (uint32_t j = 0; j < values; j++) {
        const int64_t first = static_cast<int64_t>(j) * 2 + shift;
        const float *a = first >= 0 && first < quadwords ? targets + first * 4 : kZero;
        const float *b = first + 1 >= 0 && first + 1 < quadwords ? targets + (first + 1) * 4 : kZero;
        for (int k = 0; k < lanes; k++)
            out[j * 4ull + k] = a[k] * rest + b[k] * f;
    }
}

/* The joints of the skinned programs. A vertex and its normal go through the matrix of each
 * of the vertex's joints, and the results are summed by the weights. The programs for up to
 * four joints stop at the first unused entry, the programs for one joint take the first
 * matrix with a weight of 1, the programs for two read both entries. Returns the number of
 * references to a matrix that the item did not give. */
uint32_t stage_skin(const float *positions, const float *normals, const uint8_t *indices, const float *weights,
                    uint32_t count, uint32_t joint_mode, const float *bones, uint32_t bone_count, float *positions_out,
                    float *normals_out) {
    uint32_t bad = 0;
    const uint32_t limit = joint_mode == 1 ? 1 : joint_mode == 2 ? 2 : 4;
    for (uint32_t i = 0; i < count; i++) {
        const float *p = positions + i * 4ull;
        const float *n = normals ? normals + i * 3ull : nullptr;
        float sum[3] = {0, 0, 0}, normal[3] = {0, 0, 0};
        for (uint32_t k = 0; k < limit; k++) {
            uint32_t index = indices[i * 4ull + k];
            if (index == 0xFF) {
                if (joint_mode == 4)
                    break;
                continue;
            }
            if (index >= bone_count) {
                bad++;
                continue;
            }
            const float *m = bones + index * 16ull;
            float w = joint_mode == 1 ? 1.0f : weights[i * 4ull + k];
            for (int c = 0; c < 3; c++) {
                sum[c] += w * (((m[c] * p[0] + m[4 + c] * p[1]) + m[8 + c] * p[2]) + m[12 + c]);
                if (n)
                    normal[c] += w * ((m[c] * n[0] + m[4 + c] * n[1]) + m[8 + c] * n[2]);
            }
        }
        float *out = positions_out + i * 4ull;
        out[0] = sum[0];
        out[1] = sum[1];
        out[2] = sum[2];
        out[3] = p[3];
        if (n)
            std::memcpy(normals_out + i * 3ull, normal, sizeof(normal));
    }
    return bad;
}

/* The normalisation of the skinned and highlight programs: the normal times ERLENG of
 * itself. A wide normal gets the console's result (see ConsoleNumber): its squares clamp to
 * the largest magnitude, the reciprocal of its root is about 2^-64.5, and the normal written
 * back holds the console's value, about 2^63.5 long. A zero normal stays zero on both (the
 * reciprocal of 0 is the largest magnitude, times 0). */
void stage_normalize(float *normals, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        float *n = normals + i * 3ull;
        if (wide_normal(n)) {
            ConsoleNumber c[3];
            console_normal(n, c);
            const ConsoleNumber square = dot3(c, c);
            if (square.value > 0.0) {
                const double scale = 1.0 / std::sqrt(square.value);
                for (int k = 0; k < 3; k++)
                    n[k] = host_float(c[k] * ConsoleNumber{scale});
            }
            continue;
        }
        float square = dot3(n, n);
        if (square > 0.0f) {
            float scale = 1.0f / std::sqrt(square);
            n[0] *= scale;
            n[1] *= scale;
            n[2] *= scale;
        }
    }
}

/* The clip volume of the vertex stage.
 *
 * The original drops a triangle when one of its vertices is outside the clip volume, which reaches eight
 * times as far as the picture's edges (the guard band), or is behind the camera. Ground near the camera has
 * vertices far out below or beside the camera, and behind it: the original left holes there, black corners
 * at the bottom of the picture that a television's frame mostly hid. Here x and y may reach kClipGuard
 * times farther before a vertex is out, and a vertex behind the camera is kept: the card cuts its triangles
 * where they pass the camera, since the position it is given (x, y, depth and 1 over q, all divided by q) is
 * the true one even for a negative q. The far plane stays as it was. The factor is a power of two, exact in
 * both arithmetics of the vertex stage: 256 times the guard band of a 32 : 9 picture stays inside the limit
 * of a million units that cuts the screen positions (stage_positions), so that no kept triangle is bent.
 *
 * The wider volume is for the ground alone. Scenes place the camera behind a wall or right against it and
 * count on the original's clip test to leave out the wall's triangles that pass beside or behind the camera,
 * which would otherwise fill the picture (the U.M.N. room of Episode I's Woglinde). So a triangle with a
 * vertex beyond the original's volume is kept only when it lies flat in the world, as the ground does
 * (stage_ground_guard). */
constexpr float kClipGuard = 4096.0f;
constexpr float kDirectClipW = 1.0f / 128.0f;
constexpr float kDirectClipBound = 16384.0f;
/* Trivial frustum half-space outcode bits in beyond[] (w <= 0, x < -4w, x > 4w, y < -w, y > w). */
constexpr uint16_t kFrustumOutMask = 0x10u | 0x20u | 0x40u | 0x80u | 0x100u;

/* The steps every family shares for the vertices of one strip: the multiplication by the
 * clip matrix with its clip test, the divide (or direct homogeneous clip coordinates at w ≈ 0),
 * the screen position in sixteenths of a pixel, the depth, the texture coordinates and the fog.
 * clip[i] is not 0 for a vertex outside the clip volume. */
void stage_positions(const StageInput &in, uint32_t count, Zr2dVertex *out, uint8_t *clip, float *xy = nullptr,
                     uint16_t *beyond = nullptr, float *xyz = nullptr, bool unsnapped = false) {
    const float *m = in.clip_matrix;
    const ZrViewParams &view = *in.view;
    const int32_t origin_x = static_cast<int32_t>(view.draw_origin[0] * 16.0f);
    const int32_t origin_y = static_cast<int32_t>(view.draw_origin[1] * 16.0f);
    for (uint32_t i = 0; i < count; i++) {
        const float *p = in.positions + i * 4ull;
        float x = ((m[0] * p[0] + m[4] * p[1]) + m[8] * p[2]) + m[12];
        float y = ((m[1] * p[0] + m[5] * p[1]) + m[9] * p[2]) + m[13];
        float z = ((m[2] * p[0] + m[6] * p[1]) + m[10] * p[2]) + m[14];
        float w = ((m[3] * p[0] + m[7] * p[1]) + m[11] * p[2]) + m[15];
        float limit = std::fabs(w);
        float side = limit * kClipGuard;
        /* A vertex is inside while x, y and z stay within w. The comparisons are written so
         * that a value that is not a number counts as outside. Without the clip test only a
         * vertex that cannot be divided is left out. */
        const bool w_nonzero = limit > 0.0f;
        bool inside = w_nonzero;
        bool direct_clip = false;
        if (!in.no_clip_test) {
            const bool sides_in = std::fabs(x) <= side && std::fabs(y) <= side;
            inside = sides_in && std::fabs(z) <= limit && w_nonzero;
            /* A vertex behind the camera or in front of the near plane is kept as well (kClipGuard). */
            if (!inside && sides_in && w_nonzero && (w < 0.0f || z < -limit))
                inside = true;
            /* Zero dead-zone across w = 0: only when |w| is genuinely near zero and clip coordinates
             * are bounded (never drop a real non-zero w to 0, and restore early-out on off-screen
             * vertices). */
            if (!inside && limit <= kDirectClipW) {
                const float ax = std::fabs(x), ay = std::fabs(y), az = std::fabs(z);
                const bool bounded = ax <= kDirectClipBound && ay <= kDirectClipBound && az <= kDirectClipBound;
                const bool non_origin = ax > 0.0f || ay > 0.0f || az > 0.0f;
                if (bounded && non_origin && (w <= 0.0f || z <= limit)) {
                    inside = true;
                    direct_clip = true;
                }
            }
        }
        /* A vertex kept beyond the original's volume, plus widescreen side-guard flags
         * (stage_ground_guard) and trivial frustum half-space outcodes (stage_assemble). */
        if (beyond) {
            uint16_t flags = 0;
            if (inside) {
                if (!in.no_clip_test) {
                    if (direct_clip ||
                        !(std::fabs(x) <= limit && std::fabs(y) <= limit && std::fabs(z) <= limit && limit > 0.0f))
                        flags |= 1u;
                    if (w <= 0.0f)
                        flags |= 0x10u;
                    if (x < -4.0f * w)
                        flags |= 0x20u;
                    if (x > 4.0f * w)
                        flags |= 0x40u;
                    if (y < 0.0f - w)
                        flags |= 0x80u;
                    if (y > w)
                        flags |= 0x100u;
                }
                if (!direct_clip && w > 0.0f && std::fabs(y) <= limit && std::fabs(z) <= limit)
                    flags |= 2u;
                if (x < 0.0f)
                    flags |= 4u;
                else if (x > 0.0f)
                    flags |= 8u;
            }
            beyond[i] = flags;
        }
        Zr2dVertex &v = out[i];
        if (!inside) {
            clip[i] = 1;
            v = Zr2dVertex{};
            if (xy) {
                xy[i * 2] = 0.0f;
                xy[i * 2 + 1] = 0.0f;
            }
            if (xyz) {
                xyz[i * 3] = 0.0f;
                xyz[i * 3 + 1] = 0.0f;
                xyz[i * 3 + 2] = 0.0f;
            }
            continue;
        }
        clip[i] = 0;
        if (direct_clip) {
            const float ox = x * view.screen_scale[0];
            const float oy = y * view.screen_scale[1];
            const float z_off = in.depth_offset != 0.0f ? view.screen_offset[2] + in.depth_offset : view.screen_offset[2];
            const float oz = z * view.screen_scale[2] + w * z_off;
            v.x = 0;
            v.y = 0;
            v.z = 0;
            v.q = 0.0f;
            if (xy) {
                xy[i * 2] = ox;
                xy[i * 2 + 1] = oy;
            }
            if (xyz) {
                xyz[i * 3] = ox;
                xyz[i * 3 + 1] = oy;
                xyz[i * 3 + 2] = oz;
            }
        } else {
            const float q = 1.0f / w;
            const float sx = x * q * view.screen_scale[0] + view.screen_offset[0];
            const float sy = y * q * view.screen_scale[1] + view.screen_offset[1];
            const float sz = in.depth_offset != 0.0f
                                 ? z * q * view.screen_scale[2] + (view.screen_offset[2] + in.depth_offset)
                                 : z * q * view.screen_scale[2] + view.screen_offset[2];
            /* Fixed point with 4 fraction bits by cutting the rest off, then the drawing offset.
             * Clamp only before fixed4 conversion so high-res unrounded positions never bend. */
            float cx = sx;
            float cy = sy;
            if (!(cx > -16777216.0f))
                cx = -16777216.0f;
            if (cx > 16777216.0f)
                cx = 16777216.0f;
            if (!(cy > -16777216.0f))
                cy = -16777216.0f;
            if (cy > 16777216.0f)
                cy = 16777216.0f;
            v.x = static_cast<int32_t>(cx * 16.0f) - origin_x;
            v.y = static_cast<int32_t>(cy * 16.0f) - origin_y;
            const float unrounded_x = sx - static_cast<float>(origin_x) * 0.0625f;
            const float unrounded_y = sy - static_cast<float>(origin_y) * 0.0625f;
            if (xy) {
                xy[i * 2] = unrounded_x;
                xy[i * 2 + 1] = unrounded_y;
            }
            v.z = !(sz > 0.0f) ? 0u : sz >= 16777215.0f ? 0xFFFFFFu : static_cast<uint32_t>(sz);
            const float out_z = (w > 0.0f && sz >= 0.0f && sz < 16777215.0f) ? static_cast<float>(v.z) : sz;
            if (xyz) {
                /* A raised internal resolution keeps the position's fraction: the drawing offset is
                 * taken off the unrounded position, in the order the card's stage does it. */
                xyz[i * 3] = unsnapped ? unrounded_x : static_cast<float>(v.x) * 0.0625f;
                xyz[i * 3 + 1] = unsnapped ? unrounded_y : static_cast<float>(v.y) * 0.0625f;
                xyz[i * 3 + 2] = out_z;
            }
            v.q = q;
        }
        /* The original writes s * Q, t * Q and Q. The frame takes s and t with Q beside them,
         * which is the same interpolation. */
        if (const float *pm = in.projector) {
            /* The projected texture: x and y in the projector's space fitted into the window. */
            float px = ((pm[0] * p[0] + pm[4] * p[1]) + pm[8] * p[2]) + pm[12];
            float py = ((pm[1] * p[0] + pm[5] * p[1]) + pm[9] * p[2]) + pm[13];
            v.s = px * in.projection_window[1] + in.projection_window[0];
            v.t = py * in.projection_window[3] + in.projection_window[2];
        } else if (in.screen_sample) {
            /* A copy of the picture: the place on the screen of a point near the vertex, one unit
             * further along the line of sight and moved along the normal (ZrScreenSampleParams). */
            static const float kNoNormal[3] = {0.0f, 0.0f, 0.0f}, kOrigin[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            const float *n = in.normals ? in.normals + i * 3ull : kNoNormal;
            const float *c = in.lights ? in.lights->camera : kOrigin;
            float d[3], e[3];
            const float h = ((c[0] - p[0]) * (n[0] * -0.5f) + (c[1] - p[1]) * (n[1] * -0.5f)) +
                            (c[2] - p[2]) * (n[2] * -0.5f);
            for (int k = 0; k < 3; k++)
                d[k] = p[k] - c[k];
            const float square = (d[0] * d[0] + d[1] * d[1]) + d[2] * d[2];
            const float r = square > 0.0f ? 1.0f / std::sqrt(square) : 0.0f;
            for (int k = 0; k < 3; k++)
                e[k] = ((n[k] * h) * r + d[k] * r) + p[k];
            const float ex = ((m[0] * e[0] + m[4] * e[1]) + m[8] * e[2]) + m[12];
            const float ey = ((m[1] * e[0] + m[5] * e[1]) + m[9] * e[2]) + m[13];
            const float ew = ((m[3] * e[0] + m[7] * e[1]) + m[11] * e[2]) + m[15];
            const float eq = ew != 0.0f ? 1.0f / ew : 0.0f;
            const float ux = ex * eq * view.screen_scale[0] + view.screen_offset[0];
            const float uy = ey * eq * view.screen_scale[1] + view.screen_offset[1];
            v.s = ux * in.screen_window[1] + in.screen_window[0];
            v.t = uy * in.screen_window[3] + in.screen_window[2];
        } else {
            float s = p[3] + in.uv_scroll[0];
            float t = in.tex_t[i] + in.uv_scroll[1];
            v.s = s * in.u_scale + in.u_offset;
            v.t = t * in.v_scale + in.v_offset;
        }
        if (in.fog_off) {
            v.fog = 255;
        } else if (in.fog_constant) {
            v.fog = clamp_byte(in.fog_value);
        } else {
            float fog = in.fog_params[1];
            if (!direct_clip && w > 0.0f) {
                fog = in.fog_params[2] + in.fog_params[3] * v.q;
                if (fog < in.fog_params[0])
                    fog = in.fog_params[0];
                if (fog > in.fog_params[1])
                    fog = in.fog_params[1];
            }
            v.fog = clamp_byte(fog);
        }
    }
}

/* The color of vertex i as the arrays give it, 128 for full intensity. */
inline void vertex_color(const StageInput &in, uint32_t i, float c[4]) {
    if (in.float_colors) {
        std::memcpy(c, in.float_colors + i * 4ull, 16);
    } else if (in.byte_colors) {
        const uint8_t *b = in.byte_colors + i * 4ull;
        for (int k = 0; k < 4; k++)
            c[k] = in.byte_colors_signed ? static_cast<float>(static_cast<int8_t>(b[k])) : static_cast<float>(b[k]);
    } else {
        c[0] = c[1] = c[2] = c[3] = 128.0f;
    }
}

/* Lights an item is lit from by itself, without a light set: the second and third programs. */
inline bool own_lights(const ZrLightParams *l) {
    return l && (l->program == ZR_LIGHT_PROGRAM_SIX_SPLIT || l->program == ZR_LIGHT_PROGRAM_FIELD);
}

const ZrLightParams kNoLights = {{}, {}, {1.0f, 1.0f, 1.0f, 1.0f}, {}, 0, {}, {}, ZR_LIGHT_PROGRAM_THREE, {}, {}, {}, {}, 0};

/* The color programs of the model library, as its vertex programs compute them.
 *
 * Terms, per vertex: c is the vertex color (128 for full intensity), n the normal, p the
 * position, L0 to L2 the light directions and C0 to C2 their colors.
 *
 *   D, the light: ((w0 C0 + w1 C1) + w2 C2) times the material color plus the ambient color,
 *     with wk = max(0, n . Lk). Its alpha is the material alpha.
 *   m, the mirrored direction: with t = camera - p and r its reciprocal length,
 *     a = n (n . t) and m = (a r + a r) - t r. A zero t gives r as the largest number, and
 *     every lane of m is then 0, which is what the code takes.
 *   H, the highlight: (q0 C0 + q1 C1) + q2 C2, where qk = max(0, m . Lk) squared k + 1 times
 *     (squarings), k being the material's exponent.
 *   S, the specular color times the highlight scale.
 *   P, the point lights of the families ADD and ADD_ENV: (u0 E0 + u1 E1) + u2 E2 with the
 *     light colors Ek and uk = max(0, n . ok) times the reciprocal of ok . ok, where ok runs
 *     from the vertex to light k. P adds to the color after the vertex color, on the scale of
 *     the output (128 is full intensity at distance 1). Its alpha is 0.
 *
 * A color lane is clamped to 255 and the alpha to 128 (110 in the silhouette), then cut to a
 * whole number. Where the programs clamp twice, the code does so too. The programs:
 *
 *   vertex color      c times the multiply color, plus P in the ADD family. All four lanes to 255.
 *   light             D c, plus P in ADD and ADD_ENV.
 *   highlight         min(D c, 255) + H S c. ADD_ENV adds P to the highlight first.
 *                     ADD clamps D and its alpha to 1 before the vertex color, and adds P.
 *   two strips        the first strip as the light program. The second strip is H S c with
 *                     the vertex alpha, in a strip of its own.
 *   reflection        min(D c, 255) + H S 128: the highlight takes 128 in place of the vertex
 *                     color. ADD_ENV adds P to the highlight first. ADD clamps D c to 128
 *                     and the highlight H S to 1 before it is times 128, and adds P.
 *
 * The rigid ADD family has programs of their own for the front faces and the back faces. Its
 * back face programs light every lit variant without a highlight (the caller turns such runs
 * into the light program). Its front face programs:
 *   highlight         D c + P + min(H S, 1) 128.
 *   two strips        the first strip as the light program, the second strip H times the
 *                     specular color (without the scale) times 128, alpha 128.
 *   reflection        the highlight of the front face program, and the reflection below.
 * These programs leave the normal as the file has it. The other highlight programs, and the
 * skinned programs, bring it to length 1 first when the block asks for it (in.normalize,
 * done by the caller). In the rigid ADD highlight programs the point lights still see the
 * normal as the file has it (point_normals).
 *
 * Reflection strip: the coordinates come from the mirrored direction expressed in the light
 * directions, d = (m . L0, m . L1, m . L2), turned by the reflection rotation, e = R d, where
 * the rows of R weight d's lanes: e = (R0 d.x + R1 d.y) + R2 d.z. The rigid ADD front face
 * program turns m itself. x and y of e are moved from -1..1 to 0..1 and fitted into the window
 * (start and extent of u, then of v): u = ((e.x + 1) 0.5) window1 + window0. The coordinates
 * are written times the vertex's Q, so they are perspective correct, except in the rigid ADD
 * front face program, which writes them with a Q of 1. The strip's color is the constant
 * reflection_color in every vertex.
 *
 * The map blocks of the ADD family take the normal of their point lights from the table by
 * their index.
 *
 * The routines of the six-light program by material (ZrMaterialProgram, kProgramSix...) follow
 * the comment of ZR_MATERIAL_PROGRAM_ in zr_scene.h, in its order of sums. Their second strips
 * carry their own coordinates and color in the second vertex, as the reflection strip does. */
enum ColorProgram : uint8_t {
    kProgramLight,
    kProgramHighlight,
    kProgramTwoStrips,
    kProgramReflection,
    /* The routines of the six-light program by material (ZR_MATERIAL_PROGRAM_). */
    kProgramSixHighlight,
    kProgramSixStrip,
    kProgramSixEnvironment,
    /* The point highlight of the vertex colour program (ZR_MATERIAL_PROGRAM_POINT_HIGHLIGHT). */
    kProgramPointHighlight,
    /* The emboss routine of both programs (ZR_MATERIAL_PROGRAM_EMBOSS). */
    kProgramEmboss
};

/* The color program of a run whose material has a routine of the six-light program, or the
 * program of the variant. */
ColorProgram six_color_program(uint32_t six_program, ColorProgram program) {
    return six_program == ZR_MATERIAL_PROGRAM_HIGHLIGHT         ? kProgramSixHighlight
           : six_program == ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP ? kProgramSixStrip
           : six_program == ZR_MATERIAL_PROGRAM_ENVIRONMENT     ? kProgramSixEnvironment
           : six_program == ZR_MATERIAL_PROGRAM_EMBOSS          ? kProgramEmboss
                                                                : program;
}

/* The second strip of the emboss routine at vertex i (s at p[3]): the color 128 in every lane and
 * the first layer's coordinates moved by the shift e = (V0 L.x + V1 L.y) + V2 L.z, L light 0's
 * direction times the emboss scale, then times the second scale. */
void emboss_second(const StageInput &in, const ZrLightParams &l, uint32_t i, const float *p, Zr2dVertex &second) {
    const float *v = in.emboss_vectors + i * 9ull;
    float light[3];
    for (int k = 0; k < 3; k++)
        light[k] = l.direction[0][k] * in.emboss_scale;
    float e[2];
    for (int k = 0; k < 2; k++)
        e[k] = (v[k] * light[0] + v[3 + k] * light[1]) + v[6 + k] * light[2];
    const float u = ((p[3] + in.uv_scroll[0]) + e[0]) * in.second_scale[0];
    const float t = ((in.tex_t[i] + in.uv_scroll[1]) + e[1]) * in.second_scale[1];
    second.rgba = 0x80808080u;
    second.s = u * in.reflection_u_scale + in.reflection_u_offset;
    second.t = t * in.reflection_v_scale + in.reflection_v_offset;
}

inline float lane_min(float value, float limit) {
    return value < limit ? value : limit;
}
inline ConsoleNumber lane_min(ConsoleNumber value, float limit) {
    return value < limit ? value : ConsoleNumber{limit};
}

/* P of the comment above, for a normal n at the position p. With ZR_LIGHT_POINTS_BY_DISTANCE the
 * normal is not read (it may be null): the weight is 1 times 1 / |o|^2, and the largest float for
 * a light at the vertex, where the console's division by 0 gives it. */
template <typename F> void point_sum(const ZrLightParams &l, const F *n, const float *p, F out[3]) {
    F weight[3] = {number<F>(0.0f), number<F>(0.0f), number<F>(0.0f)};
    const bool by_distance = (l.flags & ZR_LIGHT_POINTS_BY_DISTANCE) != 0;
    for (int k = 0; k < l.point_count && k < 3; k++) {
        const float o[3] = {l.point_position[k][0] - p[0], l.point_position[k][1] - p[1],
                            l.point_position[k][2] - p[2]};
        float square = (o[0] * o[0] + o[1] * o[1]) + o[2] * o[2];
        if (by_distance) {
            weight[k] = number<F>(square > 0.0f ? 1.0f / square : FLT_MAX);
            continue;
        }
        F d = (o[0] * n[0] + o[1] * n[1]) + o[2] * n[2];
        d = d > 0.0f ? d : number<F>(0.0f);
        /* A light at the vertex: d is 0, and so is the product with the largest number. */
        weight[k] = square > 0.0f ? d * (1.0f / square) : number<F>(0.0f);
    }
    for (int k = 0; k < 3; k++)
        out[k] = (weight[0] * l.point_color[0][k] + weight[1] * l.point_color[1][k]) + weight[2] * l.point_color[2][k];
}

/* What stage_colors decides once per strip. */
struct ColorSetup {
    const ZrLightParams *lights;
    bool lit;
    ColorProgram program;
    bool add_rigid, add_skinned, front_programs;
};

/* The programs for vertex i, with the normal n and the normal of the point lights pn (either
 * may be null) in the number type F. c is the vertex color. */
template <typename F>
void vertex_program(const StageInput &in, const ColorSetup &s, uint32_t i, const F *n, const F *pn, float c[4],
                    Zr2dVertex *out, uint32_t *highlight_out, Zr2dVertex *reflection_out, float fade = 1.0f) {
    const ZrLightParams &l = *s.lights;
    const ColorProgram program = s.program;
    const bool add_rigid = s.add_rigid, add_skinned = s.add_skinned, front_programs = s.front_programs;
    const float *p = in.positions + i * 4ull;
    F points[3] = {number<F>(0.0f), number<F>(0.0f), number<F>(0.0f)};
    if (in.point_lights && (pn || (l.flags & ZR_LIGHT_POINTS_BY_DISTANCE)))
        point_sum(l, pn, p, points);
    if (in.hard_step) {
        /* The step of the projected texture: no color where the normal turns away from
         * the first light direction. A vertex without a normal keeps its color. */
        if (n && !(dot3(n, l.direction[0]) > 0.0f))
            c[0] = c[1] = c[2] = 0.0f;
    }
    if (!s.lit && program == kProgramSixEnvironment && n) {
        /* The environment routine of the vertex colour program: the first strip c g without the
         * point lights, the second the same color (held to 255) plus them, with the coordinates of
         * the mirrored camera direction m through the world matrix. */
        uint32_t first = 0, second_color = 0;
        for (int k = 0; k < 3; k++) {
            const float lane = lane_min(c[k] * in.multiply_color[k], 255.0f);
            first |= color_byte(lane, 255.0f) << (k * 8);
            second_color |= color_byte(points[k] + lane, 255.0f) << (k * 8);
        }
        const uint32_t alpha_byte = color_byte(c[3] * in.multiply_color[3], 255.0f) << 24;
        out[i].rgba = first | alpha_byte;
        if (!reflection_out)
            return;
        const float t[3] = {l.camera[0] - p[0], l.camera[1] - p[1], l.camera[2] - p[2]};
        const float square = dot3(t, t);
        const float r = square > 0.0f ? 1.0f / std::sqrt(square) : 0.0f;
        const F along = dot3(n, t);
        F m[3];
        for (int k = 0; k < 3; k++) {
            F a = n[k] * along;
            m[k] = (a * r + a * r) - t[k] * r;
        }
        Zr2dVertex &second = reflection_out[i];
        second = out[i];
        second.rgba = second_color | alpha_byte;
        const float *w = in.world;
        F e[2];
        for (int k = 0; k < 2; k++)
            e[k] = (m[0] * w[k] + m[1] * w[3 + k]) + m[2] * w[6 + k];
        F u = ((e[0] + 1.0f) * 0.5f) * in.second_scale[0];
        F v = ((e[1] + 1.0f) * 0.5f) * in.second_scale[1];
        second.s = host_float(u * in.reflection_u_scale + in.reflection_u_offset);
        second.t = host_float(v * in.reflection_v_scale + in.reflection_v_offset);
        return;
    }
    if (!s.lit && program == kProgramEmboss) {
        /* The emboss routine of the vertex colour program: c plus the point lights held to 255, the
         * alpha c g. */
        uint32_t rgba = color_byte(c[3] * in.multiply_color[3], 255.0f) << 24;
        for (int k = 0; k < 3; k++)
            rgba |= color_byte(c[k] + points[k], 255.0f) << (k * 8);
        out[i].rgba = rgba;
        if (reflection_out) {
            reflection_out[i] = out[i];
            emboss_second(in, l, i, p, reflection_out[i]);
        }
        return;
    }
    if (!s.lit && program == kProgramPointHighlight && n) {
        /* The point highlight of the vertex colour program: (c S) q, q from the camera direction
         * mirrored at the normal and the direction to the material's point. */
        const float o[3] = {in.point[0] - p[0], in.point[1] - p[1], in.point[2] - p[2]};
        const float o_square = (o[0] * o[0] + o[1] * o[1]) + o[2] * o[2];
        const float o_r = o_square > 0.0f ? 1.0f / std::sqrt(o_square) : 0.0f;
        const float to_point[3] = {o[0] * o_r, o[1] * o_r, o[2] * o_r};
        const float t[3] = {l.camera[0] - p[0], l.camera[1] - p[1], l.camera[2] - p[2]};
        const float square = dot3(t, t);
        const float r = square > 0.0f ? 1.0f / std::sqrt(square) : 0.0f;
        const F along = dot3(n, t);
        F m[3];
        for (int k = 0; k < 3; k++) {
            F a = n[k] * along;
            m[k] = (a * r + a * r) - t[k] * r;
        }
        F q = dot3(m, to_point);
        q = q > 0.0f ? q : number<F>(0.0f);
        for (int step = 0; step < in.squarings; step++)
            q = q * q;
        uint32_t rgba = color_byte(c[3] * in.multiply_color[3], 255.0f) << 24;
        for (int k = 0; k < 3; k++)
            rgba |= color_byte(q * (c[k] * in.specular[k]), 255.0f) << (k * 8);
        out[i].rgba = rgba;
        return;
    }
    if (!s.lit) {
        out[i].rgba = color_byte(c[0] * in.multiply_color[0] + points[0], 255.0f) |
                      color_byte(c[1] * in.multiply_color[1] + points[1], 255.0f) << 8 |
                      color_byte(c[2] * in.multiply_color[2] + points[2], 255.0f) << 16 |
                      color_byte(c[3] * in.multiply_color[3], 255.0f) << 24;
        return;
    }

    /* D. */
    F weight[3] = {number<F>(0.0f), number<F>(0.0f), number<F>(0.0f)};
    if (n) {
        for (int k = 0; k < 3; k++) {
            F d = dot3(n, l.direction[k]);
            weight[k] = d > 0.0f ? d : number<F>(0.0f);
        }
    }
    /* The field program, in the console's order of operations (ZR_LIGHT_PROGRAM_FIELD in
     * zr_scene.h). Its emboss routine is the second program's, below. The alpha takes the fade by
     * the plane after the material alpha, and is held to 255. */
    const bool field = l.program == ZR_LIGHT_PROGRAM_FIELD && program != kProgramEmboss;
    uint32_t field_alpha = 0;
    if (field) {
        float alpha = c[3] * in.material_color[3];
        if (const float *f = in.alpha_fade) {
            /* The LIGHT routine's loop reads the length l where the plane's c belongs (a defect of
             * the console's program, ZR_LIGHT_FIX_FADE_PLANE corrects it). */
            const bool kept_defect = program == kProgramLight && !(l.flags & ZR_LIGHT_FIX_FADE_PLANE);
            const float k = kept_defect ? f[5] : f[2];
            float d = (((f[0] * p[0] + f[1] * p[1]) + k * p[2]) + f[3]) - f[4];
            alpha = alpha * f[6];
            d = d > 0.0f ? d : 0.0f;
            d = d < f[5] ? d : f[5];
            alpha = alpha * d;
        }
        field_alpha = color_byte(alpha, 255.0f) << 24;
        if (highlight_out)
            highlight_out[i] = 0;
        if (program == kProgramLight) {
            /* (((C0 c) w0 + (C1 c) w1) + (C2 c) w2) + A c. */
            uint32_t rgba = field_alpha;
            for (int k = 0; k < 3; k++) {
                F value = ((weight[0] * (l.color[0][k] * c[k]) + weight[1] * (l.color[1][k] * c[k])) +
                           weight[2] * (l.color[2][k] * c[k])) +
                          l.ambient[k] * c[k];
                rgba |= color_byte(value, 255.0f) << (k * 8);
            }
            out[i].rgba = rgba;
            return;
        }
    }
    F diffuse[4];
    F split_upper[3], split_lower[3];
    if (l.program == ZR_LIGHT_PROGRAM_SIX_SPLIT || (l.program == ZR_LIGHT_PROGRAM_FIELD && program == kProgramEmboss)) {
        /* The program of six lights and the split ambient, in its order of sums: the lights 3 to
         * 5 with the upper ambient times h, and the lights 0 to 2 with the lower ambient times
         * 1 - h, each a chain of products added to the last. */
        F more[3] = {number<F>(0.0f), number<F>(0.0f), number<F>(0.0f)};
        F h = number<F>(0.5f);
        if (n) {
            for (int k = 0; k < 3; k++) {
                F d = dot3(n, l.direction_more[k]);
                more[k] = d > 0.0f ? d : number<F>(0.0f);
            }
            h = (dot3(n, l.split_axis) + 1.0f) * 0.5f;
        }
        F low = h * -1.0f + 1.0f; /* 1 - h, the same value */
        for (int k = 0; k < 3; k++) {
            F upper = ((more[0] * l.color_more[0][k] + more[1] * l.color_more[1][k]) + more[2] * l.color_more[2][k]) +
                      h * l.ambient[k];
            F lower =
                ((weight[0] * l.color[0][k] + weight[1] * l.color[1][k]) + weight[2] * l.color[2][k]) + low * l.ambient_lower[k];
            diffuse[k] = upper + lower;
            split_upper[k] = upper;
            split_lower[k] = lower;
        }
    } else {
        for (int k = 0; k < 3; k++) {
            F sum = (weight[0] * l.color[0][k] + weight[1] * l.color[1][k]) + weight[2] * l.color[2][k];
            diffuse[k] = sum * in.material_color[k] + l.ambient[k];
        }
    }
    diffuse[3] = number<F>(in.material_color[3]);

    if (program == kProgramLight) {
        uint32_t rgba = 0;
        if (l.program == ZR_LIGHT_PROGRAM_SIX_SPLIT) {
            /* That program sums the upper half times c, the point lights and the lower half times c. */
            for (int k = 0; k < 3; k++)
                rgba |= color_byte((split_upper[k] * c[k] + points[k]) + split_lower[k] * c[k], 255.0f) << (k * 8);
            out[i].rgba = rgba | color_byte(diffuse[3] * c[3], in.alpha_limit) << 24;
            return;
        }
        for (int k = 0; k < 3; k++)
            rgba |= color_byte(points[k] + diffuse[k] * c[k], 255.0f) << (k * 8);
        out[i].rgba = rgba | color_byte(diffuse[3] * c[3], in.alpha_limit) << 24;
        return;
    }

    /* m, d and H. */
    const float t[3] = {l.camera[0] - p[0], l.camera[1] - p[1], l.camera[2] - p[2]};
    const float square = dot3(t, t);
    const float r = square > 0.0f ? 1.0f / std::sqrt(square) : 0.0f;
    const F along = dot3(n, t);
    F m[3];
    for (int k = 0; k < 3; k++) {
        F a = n[k] * along;
        m[k] = (a * r + a * r) - t[k] * r;
    }
    F in_lights[3], power[3];
    for (int k = 0; k < 3; k++) {
        in_lights[k] = dot3(m, l.direction[k]);
        F q = in_lights[k] > 0.0f ? in_lights[k] : number<F>(0.0f);
        for (int step = 0; step < in.squarings; step++)
            q = q * q;
        power[k] = q;
    }
    if (field) {
        /* D = ((C0 w0 + C1 w1) + C2 w2) + A, the first strip min(D c, 255), and
         * H = ((C0 (c S)) q0 + (C1 (c S)) q1) + (C2 (c S)) q2. */
        uint32_t rgba = field_alpha, second_color = field_alpha;
        for (int k = 0; k < 3; k++) {
            F lit = lane_min(
                (((weight[0] * l.color[0][k] + weight[1] * l.color[1][k]) + weight[2] * l.color[2][k]) + l.ambient[k]) *
                    c[k],
                255.0f);
            const float cs = c[k] * in.specular[k];
            F shine_k = (power[0] * (l.color[0][k] * cs) + power[1] * (l.color[1][k] * cs)) + power[2] * (l.color[2][k] * cs);
            rgba |= color_byte(program == kProgramSixHighlight ? shine_k + lit : lit, 255.0f) << (k * 8);
            second_color |= (program == kProgramSixEnvironment ? color_byte(c[k], 255.0f) : color_byte(shine_k, 255.0f))
                            << (k * 8);
        }
        out[i].rgba = rgba;
        if (!reflection_out || program == kProgramSixHighlight)
            return;
        Zr2dVertex &second = reflection_out[i];
        second = out[i];
        second.rgba = second_color;
        if (program == kProgramSixStrip) {
            const float u = (p[3] + in.second_scroll[0]) * in.second_scale[0];
            const float v = (in.tex_t[i] + in.second_scroll[1]) * in.second_scale[1];
            second.s = u * in.reflection_u_scale + in.reflection_u_offset;
            second.t = v * in.reflection_v_scale + in.reflection_v_offset;
        } else {
            const float *w = in.world;
            F e[2];
            for (int k = 0; k < 2; k++)
                e[k] = (m[0] * w[k] + m[1] * w[3 + k]) + m[2] * w[6 + k];
            F u = ((e[0] + 1.0f) * 0.5f) * in.second_scale[0];
            F v = ((e[1] + 1.0f) * 0.5f) * in.second_scale[1];
            second.s = host_float(u * in.reflection_u_scale + in.reflection_u_offset);
            second.t = host_float(v * in.reflection_v_scale + in.reflection_v_offset);
        }
        return;
    }
    F shine[3];
    for (int k = 0; k < 3; k++)
        shine[k] = (power[0] * l.color[0][k] + power[1] * l.color[1][k]) + power[2] * l.color[2][k];

    uint32_t rgba = 0;
    F alpha = diffuse[3] * c[3];
    if (program == kProgramSixHighlight || program == kProgramSixEnvironment || program == kProgramSixStrip ||
        program == kProgramEmboss) {
        /* The routines of the six-light program by material. The emboss routine has no point lights. */
        for (int k = 0; k < 3; k++) {
            F value = program == kProgramSixStrip ? (split_lower[k] * c[k] + points[k]) + split_upper[k] * c[k]
                      : program == kProgramEmboss
                          ? shine[k] * (c[k] * in.specular[k]) +
                                lane_min(split_lower[k] * c[k] + split_upper[k] * c[k], 255.0f)
                          : (shine[k] * (c[k] * in.specular[k]) + points[k]) +
                                lane_min(split_lower[k] * c[k] + split_upper[k] * c[k], 255.0f);
            rgba |= color_byte(value, 255.0f) << (k * 8);
        }
        const uint32_t alpha_byte = color_byte(alpha, in.alpha_limit);
        out[i].rgba = rgba | alpha_byte << 24;
        if (!reflection_out)
            return;
        Zr2dVertex &second = reflection_out[i];
        second = out[i];
        if (program == kProgramEmboss) {
            emboss_second(in, l, i, p, second);
        } else if (program == kProgramSixStrip) {
            /* H (c S), S times the fade factor, with the coordinates of the second layer. */
            uint32_t color = alpha_byte << 24;
            for (int k = 0; k < 3; k++) {
                const float specular = in.fade_specular ? in.specular[k] * fade : in.specular[k];
                color |= color_byte(shine[k] * (c[k] * specular), 255.0f) << (k * 8);
            }
            second.rgba = color;
            const float u = (p[3] + in.second_scroll[0]) * in.second_scale[0];
            const float v = (in.tex_t[i] + in.second_scroll[1]) * in.second_scale[1];
            second.s = u * in.reflection_u_scale + in.reflection_u_offset;
            second.t = v * in.reflection_v_scale + in.reflection_v_offset;
        } else if (program == kProgramSixEnvironment) {
            /* The vertex color, and e = m through the world matrix fitted into the coordinates. */
            uint32_t color = alpha_byte << 24;
            for (int k = 0; k < 3; k++)
                color |= color_byte(c[k], 255.0f) << (k * 8);
            second.rgba = color;
            const float *w = in.world;
            F e[2];
            for (int k = 0; k < 2; k++)
                e[k] = (m[0] * w[k] + m[1] * w[3 + k]) + m[2] * w[6 + k];
            F u = ((e[0] + 1.0f) * 0.5f) * in.second_scale[0];
            F v = ((e[1] + 1.0f) * 0.5f) * in.second_scale[1];
            second.s = host_float(u * in.reflection_u_scale + in.reflection_u_offset);
            second.t = host_float(v * in.reflection_v_scale + in.reflection_v_offset);
        }
        return;
    }
    if (front_programs) {
        /* The rigid ADD front face programs. */
        for (int k = 0; k < 3; k++) {
            F lit_color = diffuse[k] * c[k];
            F value = program == kProgramTwoStrips
                          ? points[k] + lit_color
                          : (points[k] + lane_min(shine[k] * in.specular[k], 1.0f) * 128.0f) + lit_color;
            rgba |= color_byte(value, 255.0f) << (k * 8);
        }
        if (program == kProgramTwoStrips && highlight_out)
            highlight_out[i] = color_byte(shine[0] * in.specular_color[0] * 128.0f, 255.0f) |
                               color_byte(shine[1] * in.specular_color[1] * 128.0f, 255.0f) << 8 |
                               color_byte(shine[2] * in.specular_color[2] * 128.0f, 255.0f) << 16 | 128u << 24;
    } else if (add_rigid && program == kProgramHighlight) {
        for (int k = 0; k < 3; k++) {
            F value = (points[k] + shine[k] * in.specular[k] * c[k]) + lane_min(diffuse[k], 1.0f) * c[k];
            rgba |= color_byte(value, 255.0f) << (k * 8);
        }
        alpha = lane_min(diffuse[3], 1.0f) * c[3];
    } else if (add_rigid && program == kProgramReflection) {
        for (int k = 0; k < 3; k++) {
            F lit_color = lane_min(lane_min(diffuse[k] * c[k], 255.0f), 128.0f);
            F value = (points[k] + lane_min(shine[k] * in.specular[k], 1.0f) * 128.0f) + lit_color;
            rgba |= color_byte(value, 255.0f) << (k * 8);
        }
    } else if (program == kProgramTwoStrips) {
        for (int k = 0; k < 3; k++)
            rgba |= color_byte(points[k] + diffuse[k] * c[k], 255.0f) << (k * 8);
        if (highlight_out) {
            /* ADD multiplies the highlight by S and then by c, the others multiply c by S first. */
            uint32_t second = color_byte(c[3], 128.0f) << 24;
            for (int k = 0; k < 3; k++)
                second |=
                    color_byte(add_rigid ? (shine[k] * in.specular[k]) * c[k] : shine[k] * (c[k] * in.specular[k]),
                               255.0f)
                    << (k * 8);
            highlight_out[i] = second;
        }
    } else {
        /* The highlight and reflection programs of ENV, PLAIN and ADD_ENV. */
        const bool reflection = program == kProgramReflection;
        for (int k = 0; k < 3; k++) {
            F lit_color = lane_min(diffuse[k] * c[k], 255.0f);
            F highlight = shine[k] * in.specular[k] * (reflection ? 128.0f : c[k]);
            F value = add_skinned ? (points[k] + highlight) + lit_color : lit_color + highlight;
            rgba |= color_byte(value, 255.0f) << (k * 8);
        }
    }
    out[i].rgba = rgba | color_byte(alpha, in.alpha_limit) << 24;

    if (program == kProgramReflection && reflection_out) {
        const F *e_from = front_programs ? m : in_lights;
        F e[2] = {e_from[0], e_from[1]};
        if (const float *R = in.reflection_rotation) {
            e[0] = (R[0] * e_from[0] + R[4] * e_from[1]) + R[8] * e_from[2];
            e[1] = (R[1] * e_from[0] + R[5] * e_from[1]) + R[9] * e_from[2];
        }
        F u = ((e[0] + 1.0f) * 0.5f) * in.reflection_window[1] + in.reflection_window[0];
        F v = ((e[1] + 1.0f) * 0.5f) * in.reflection_window[3] + in.reflection_window[2];
        Zr2dVertex &second = reflection_out[i];
        second = out[i];
        second.s = host_float(u * in.reflection_u_scale + in.reflection_u_offset);
        second.t = host_float(v * in.reflection_v_scale + in.reflection_v_offset);
        if (front_programs)
            second.q = 1.0f;
        second.rgba = in.reflection_color;
    }
}

/* ZrMaterialProgram.distance_fade for the vertex at p: the distance d from the camera, and past the
 * start s (the whole part of d - s above 0) the alpha c[3] times 1 - |d - s| / r, held at 0, in the
 * order of the original's program. */
void distance_fade(const float *f, const float *camera, const float *p, float c[4]) {
    const float d[3] = {camera[0] - p[0], camera[1] - p[1], camera[2] - p[2]};
    const float past = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) - f[0];
    if (!(past >= 1.0f))
        return;
    const float keep = 1.0f - std::fabs(past) / f[1];
    c[3] = c[3] * (keep > 0.0f ? keep : 0.0f);
}

/* ZrDrawItem.alpha_fade for the vertex at p: its alpha c[3] times 1 / l, then times the distance from
 * the plane past the start held to 0 to l, in the order of the original's program. Returns the fade
 * factor that the program kept beside: 1 / l times that distance. */
float alpha_fade(const float *f, const float *p, float c[4]) {
    float d = (((f[0] * p[0] + f[1] * p[1]) + f[2] * p[2]) + f[3]) - f[4];
    c[3] = c[3] * f[6];
    d = d > 0.0f ? d : 0.0f;
    d = d < f[5] ? d : f[5];
    c[3] = c[3] * d;
    return f[6] * d;
}

void stage_colors(const StageInput &in, uint32_t count, const uint8_t *clip, Zr2dVertex *out, uint32_t *highlight_out,
                  Zr2dVertex *reflection_out) {
    ColorSetup s;
    s.lights = in.lights ? in.lights : &kNoLights;
    s.lit = in.variant != ZR_VARIANT_VERTEX_COLOR;
    s.program = !s.lit || !in.normals                              ? kProgramLight
                : in.variant == ZR_VARIANT_SPECULAR                ? kProgramHighlight
                : in.variant == ZR_VARIANT_SPECULAR_TWO_STRIPS     ? kProgramTwoStrips
                : in.variant == ZR_VARIANT_REFLECTION              ? kProgramReflection
                                                                   : kProgramLight;
    const bool field = s.lit && s.lights->program == ZR_LIGHT_PROGRAM_FIELD;
    if (s.lit && in.normals && (s.lights->program == ZR_LIGHT_PROGRAM_SIX_SPLIT || field))
        s.program = six_color_program(in.six_program, s.program);
    /* The field program has no routines by the variant: they are its LIGHT routine. */
    if (field && s.program != kProgramSixHighlight && s.program != kProgramSixStrip &&
        s.program != kProgramSixEnvironment && s.program != kProgramEmboss)
        s.program = kProgramLight;
    if (!s.lit && in.normals && in.six_program == ZR_MATERIAL_PROGRAM_ENVIRONMENT)
        s.program = kProgramSixEnvironment;
    if (!s.lit && in.normals && in.six_program == ZR_MATERIAL_PROGRAM_POINT_HIGHLIGHT)
        s.program = kProgramPointHighlight;
    if (!s.lit && in.normals && in.six_program == ZR_MATERIAL_PROGRAM_EMBOSS)
        s.program = kProgramEmboss;
    s.add_rigid = in.family == ZR_FAMILY_ADD;
    s.add_skinned = in.family == ZR_FAMILY_ADD_ENV;
    s.front_programs = s.add_rigid && in.sides == ZR_SIDES_FRONT;
    const float *table =
        (in.point_lights || in.hard_step) && !in.normals && in.normal_indices ? normal_table() : nullptr;
    for (uint32_t i = 0; i < count; i++) {
        /* A vertex outside the clip volume is drawn by no triangle. Its outputs are written all
         * the same (stage_positions cleared its vertex), so that nothing after reads what an
         * earlier run left in the scene's work arrays. */
        if (clip[i]) {
            if (highlight_out)
                highlight_out[i] = 0;
            if (reflection_out)
                reflection_out[i] = Zr2dVertex{};
            continue;
        }
        if (in.flat) {
            out[i].rgba = in.flat_color;
            continue;
        }
        float c[4];
        vertex_color(in, i, c);
        float fade = 1.0f;
        /* The emboss routine has no fade by the plane, and the field program fades in its own order. */
        if (in.alpha_fade && s.program != kProgramEmboss && !field)
            fade = alpha_fade(in.alpha_fade, in.positions + i * 4ull, c);
        if (in.distance_fade[1] != 0.0f)
            distance_fade(in.distance_fade, s.lights->camera, in.positions + i * 4ull, c);
        const float *n = in.normals ? in.normals + i * 3ull : nullptr;
        const float *table_normal =
            table && in.normal_indices[i] < kNormalTableSize ? table + in.normal_indices[i] * 3ull : nullptr;
        /* The normal of the point lights, and the one of the hard step. */
        const float *pn = in.point_lights ? (in.point_normals ? in.point_normals + i * 3ull : n ? n : table_normal)
                                          : nullptr;
        const float *hn = n ? n : table_normal;
        if ((n && wide_normal(n)) || (pn && wide_normal(pn))) {
            ConsoleNumber wide_n[3], wide_pn[3];
            if (n)
                console_normal(n, wide_n);
            if (pn)
                console_normal(pn, wide_pn);
            if (!n && in.hard_step && hn && !(dot3(hn, s.lights->direction[0]) > 0.0f))
                c[0] = c[1] = c[2] = 0.0f;
            vertex_program<ConsoleNumber>(in, s, i, n ? wide_n : nullptr, pn ? wide_pn : nullptr, c, out,
                                          highlight_out, reflection_out, fade);
        } else {
            if (!n && in.hard_step && hn && !(dot3(hn, s.lights->direction[0]) > 0.0f))
                c[0] = c[1] = c[2] = 0.0f;
            vertex_program<float>(in, s, i, n, pn, c, out, highlight_out, reflection_out, fade);
        }
    }
}

/* The face test of the passes that draw one side. skip[i] is set for a triangle that the
 * pass does not draw, by the sign of the dot product of the triangle's normal with the
 * direction from its last vertex to the camera.
 *
 * The rigid families read the face normals of the block, which point into the surface: a
 * triangle faces the camera when the product is negative. The skinned families build the
 * normal from the last three positions after the joints, as the cross product of two edges
 * with the edge order swapped on every vertex. The swap is chosen so that the result points
 * the way the stored face normals of rigid blocks do: against (p1 - p0) x (p2 - p0) for an
 * even vertex of the strip and along it for an odd one. Measured over the blocks of a field
 * scene, this rule gives the sign of the stored normal for every triangle.
 *
 * A rigid block without face normals takes the same rule. The original's program read the
 * normal array at 3n + 1 of the batch buffer, which such a block does not upload, so its test
 * used values that an earlier batch left there and had no rule of its own. The rule of the
 * stored normals is what the block's face flag asks for. The program sums the product as
 * (x + z) + y and takes the sign flag of the sum: a product of exactly 0 is not negative and
 * counts as a back face. */
void stage_face_test(const StageInput &in, uint32_t count, uint8_t *skip) {
    static const float kOrigin[4] = {0, 0, 0, 0};
    const float *camera = in.lights ? in.lights->camera : kOrigin;
    skip[0] = 0;
    if (count > 1)
        skip[1] = 0;
    for (uint32_t i = 2; i < count; i++) {
        const float *p2 = in.positions + i * 4ull;
        float normal[3];
        if (in.skinned || !in.face_normals) {
            const float *p0 = p2 - 8, *p1 = p2 - 4;
            float a[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
            float b[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
            float sign = (i & 1) ? 1.0f : -1.0f;
            normal[0] = sign * (a[1] * b[2] - a[2] * b[1]);
            normal[1] = sign * (a[2] * b[0] - a[0] * b[2]);
            normal[2] = sign * (a[0] * b[1] - a[1] * b[0]);
        } else {
            std::memcpy(normal, in.face_normals + i * 3ull, sizeof(normal));
        }
        float to_camera[3] = {camera[0] - p2[0], camera[1] - p2[1], camera[2] - p2[2]};
        float product = (normal[0] * to_camera[0] + normal[2] * to_camera[2]) + normal[1] * to_camera[1];
        bool front = product < 0.0f;
        skip[i] = in.sides == ZR_SIDES_FRONT ? !front : front;
    }
}

/* ZrDrawItem.plane_drop: marks in skip the triangles that end at a vertex beyond the planes. */
void stage_plane_drop(const StageInput &in, uint32_t count, uint8_t *skip) {
    const float *f = in.plane_drop, *w = in.world;
    for (uint32_t i = 2; i < count; i++) {
        const float *p = in.positions + i * 4ull;
        float world[3];
        for (int c = 0; c < 3; c++)
            world[c] = ((p[0] * w[c] + p[1] * w[3 + c]) + p[2] * w[6 + c]) + w[9 + c];
        const float first = (((f[0] * world[0] + f[1] * world[1]) + f[2] * world[2]) + -0.01f) + f[3];
        const float second = ((f[4] * world[0] + f[5] * world[1]) + f[6] * world[2]) + f[7];
        if (!(first < 0.0f && second < 0.0f))
            skip[i] = 1;
    }
}

/* ZrDrawItem.facing_drop: marks in skip the triangles that end at a vertex whose normal turns away
 * from the direction or from the centre. */
void stage_facing_drop(const StageInput &in, uint32_t count, uint8_t *skip) {
    const float *f = in.facing_drop;
    const float *table = !in.normals && in.normal_indices ? normal_table() : nullptr;
    for (uint32_t i = 2; i < count; i++) {
        const float *n = in.normals ? in.normals + i * 3ull
                         : table && in.normal_indices[i] < kNormalTableSize ? table + in.normal_indices[i] * 3ull
                                                                             : nullptr;
        if (!n)
            continue;
        const float *p = in.positions + i * 4ull;
        const float toward = (n[0] * f[0] + n[1] * f[1]) + n[2] * f[2];
        const float centre = ((f[4] - p[0]) * n[0] + (f[5] - p[1]) * n[1]) + (f[6] - p[2]) * n[2];
        if (toward < 0.0f || centre < 0.0f)
            skip[i] = 1;
    }
}

/* Marks in skip the triangles with a vertex that stage_positions kept beyond the original's clip
 * volume (beyond bit 0) unless:
 *   (a) keep_sloped is set and the triangle is sloped/non-vertical (world.x^2 + world.z^2 <=
 *       4 * world.y^2, within ~63.4 degrees of horizontal, e.g. sloped cockpit canopies and water,
 *       while keeping dead-vertical walls/holograms like MC_ELS01 holo01 subject to the guard), OR
 *   (b) the triangle lies flat in the world (world normal within 45 degrees of vertical), except
 *       when it has a vertex behind the camera (w <= 0, beyond bit 4) and fails the upward ground
 *       clearance check: it is dropped if it faces downward in the world (e.g. a ceiling as in
 *       Episode I's ev1071 MC_VOK02 ten002), lies wholly above the camera's world Y (e.g. ev3062
 *       MC_KUK02 polySurface361F), lies on/behind the camera side of its plane (signed distance
 *       <= 0), or rises above the camera's world Y while the camera sits within 0.25 world units
 *       of its plane (e.g. a sloped console cutting across the lens as in ev2380 MC_UTK03
 *       polySurface33085). Upward-facing ground below the camera, uphill ramps with >= 0.25
 *       clearance above their plane, and positive-w panels stay kept, OR
 *   (c) all 3 vertices lie strictly on one side (all clip.x < 0 or all clip.x > 0, beyond bits 2/3)
 *       and either all 3 vertices are only horizontally outside the clip volume (beyond bit 1) or
 *       its camera-space geometric normal faces sideways (n_cam.x^2 > n_cam.z^2). */
void stage_ground_guard(const StageInput &in, uint32_t count, const uint16_t *beyond, uint8_t *skip,
                        bool keep_sloped = false) {
    const float *w = in.world;
    const float *m = in.clip_matrix;
    const float lx2 = (m[0] * m[0] + m[4] * m[4]) + m[8] * m[8];
    const float lz2 = (m[3] * m[3] + m[7] * m[7]) + m[11] * m[11];
    for (uint32_t i = 2; i < count; i++) {
        const uint16_t b0 = beyond[i - 2], b1 = beyond[i - 1], b2 = beyond[i];
        if (!((b0 | b1 | b2) & 1u))
            continue;
        const uint16_t all = b0 & b1 & b2;
        if (all & kFrustumOutMask)
            continue;
        if ((all & 2u) && (all & (4u | 8u)))
            continue;
        const float *p2 = in.positions + i * 4ull;
        const float *p0 = p2 - 8, *p1 = p2 - 4;
        const float a[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
        const float b[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
        const float n[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        float world[3];
        for (int c = 0; c < 3; c++)
            world[c] = (n[0] * w[c] + n[1] * w[3 + c]) + n[2] * w[6 + c];
        const float horiz2 = world[0] * world[0] + world[2] * world[2];
        const float vert2 = world[1] * world[1];
        if (keep_sloped && horiz2 <= 4.0f * vert2)
            continue;
        if (horiz2 <= vert2) {
            if (!((b0 | b1 | b2) & 0x10u) || !(in.view->camera.flags & ZR_VIEW_CAMERA_VALID))
                continue;
            const bool downward = (i & 1u) ? (world[1] > 0.0f) : (world[1] < 0.0f);
            if (!downward) {
                const float wy0 = ((p0[0] * w[1] + p0[1] * w[4]) + p0[2] * w[7]) + w[10];
                const float wy1 = ((p1[0] * w[1] + p1[1] * w[4]) + p1[2] * w[7]) + w[10];
                const float wy2 = ((p2[0] * w[1] + p2[1] * w[4]) + p2[2] * w[7]) + w[10];
                const float *cam = in.view->camera.position;
                const float cam_y = cam[1];
                const bool above = wy0 > cam_y && wy1 > cam_y && wy2 > cam_y;
                if (!above) {
                    const float wx0 = ((p0[0] * w[0] + p0[1] * w[3]) + p0[2] * w[6]) + w[9];
                    const float wz0 = ((p0[0] * w[2] + p0[1] * w[5]) + p0[2] * w[8]) + w[11];
                    const float sign = (i & 1u) ? -1.0f : 1.0f;
                    const float ox = sign * world[0], oy = sign * world[1], oz = sign * world[2];
                    const float dot = ((cam[0] - wx0) * ox + (cam[1] - wy0) * oy) + (cam[2] - wz0) * oz;
                    const bool below_all = wy0 <= cam_y && wy1 <= cam_y && wy2 <= cam_y;
                    const float len2 = horiz2 + vert2;
                    if (dot > 0.0f && (below_all || 0.0625f * len2 <= dot * dot))
                        continue;
                }
            }
        }
        if (all & (4u | 8u)) {
            const float nx = (n[0] * m[0] + n[1] * m[4]) + n[2] * m[8];
            const float nz = (n[0] * m[3] + n[1] * m[7]) + n[2] * m[11];
            if ((nx * nx) * lz2 > (nz * nz) * lx2)
                continue;
        }
        skip[i] = 1;
    }
}

/* Walks a strip and appends the corners of the triangles that survive, as indices into the
 * strip: a triangle is dropped when one of its three vertices is outside the clip volume, or
 * when the face test marked it. */
void stage_assemble(const uint8_t *clip, const uint16_t *beyond, const uint8_t *skip, uint32_t count,
                    std::vector<uint32_t> &triangles, uint32_t &rejected, uint32_t &culled) {
    for (uint32_t i = 2; i < count; i++) {
        if ((clip[i] | clip[i - 1] | clip[i - 2]) ||
            (beyond && ((beyond[i] & beyond[i - 1] & beyond[i - 2]) & kFrustumOutMask) != 0)) {
            rejected++;
            continue;
        }
        if (skip && skip[i]) {
            culled++;
            continue;
        }
        triangles.push_back(i - 2);
        triangles.push_back(i - 1);
        triangles.push_back(i);
    }
}

/* ---- The break-up (ZrDrawItem.break_up) ---- */

/* The triangles of a strip taken apart (break_up_run), three vertices each: as stage_assemble, without
 * the face test, which the break-up does not make. skip is the ground guard's mark at the third
 * vertex of a triangle, or null. */
void break_up_assemble(const uint8_t *clip, const uint16_t *beyond, const uint8_t *skip, uint32_t count,
                       std::vector<uint32_t> &triangles, uint32_t &rejected) {
    for (uint32_t i = 2; i < count; i += 3) {
        if ((clip[i] | clip[i - 1] | clip[i - 2]) ||
            (beyond && ((beyond[i] & beyond[i - 1] & beyond[i - 2]) & kFrustumOutMask) != 0) ||
            (skip && skip[i])) {
            rejected++;
            continue;
        }
        triangles.push_back(i - 2);
        triangles.push_back(i - 1);
        triangles.push_back(i);
    }
}

/* A float from its bits: the constants of the original's program. */
inline float float_bits(uint32_t bits) {
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

/* The sine of the break-up program: x less the nearest whole multiple n of pi (x / pi plus or less a
 * half, cut toward zero), the odd polynomial to the ninth power in its order of sums, and the sign
 * turned for an odd n. */
float break_up_sine(float x) {
    const float inverse_pi = float_bits(0x3ea2f983u), pi = float_bits(0x40490fdbu);
    const float near = std::signbit(x) ? -0.5f + x * inverse_pi : 0.5f + x * inverse_pi;
    const int32_t n = near >= 2147483520.0f    ? INT32_MAX
                      : near <= -2147483520.0f ? INT32_MIN
                                               : static_cast<int32_t>(near);
    const float r = x - static_cast<float>(n) * pi;
    const float r2 = r * r, r3 = r * r2, r5 = r3 * r2, r7 = r5 * r2, r9 = r7 * r2;
    const float sum = (((r + r3 * float_bits(0xbe2aaaa4u)) + r5 * float_bits(0x3c08873eu)) + r7 * float_bits(0xb94fb21fu)) +
                      r9 * float_bits(0x362e9bf5u);
    return (n & 1) ? 0.0f - sum : sum;
}

/* The reciprocal of the length of v (3 lanes), 0 for a zero vector: the piece moves nowhere. */
float break_up_reciprocal(const float v[3]) {
    const float square = (v[0] * v[0] + v[1] * v[1]) + v[2] * v[2];
    return square > 0.0f ? 1.0f / std::sqrt(square) : 0.0f;
}

/* v through the rotation of the break-up, the rows times the lanes of v added in order, plus add. */
void break_up_turn(const ZrBreakUp &b, const float v[3], const float add[3], float out[3]) {
    for (int k = 0; k < 3; k++)
        out[k] = ((b.rotation[0][k] * v[0] + b.rotation[1][k] * v[1]) + b.rotation[2][k] * v[2]) + add[k];
}

/* Takes the run's strip apart into its n - 2 triangles, three vertices each, in the scene's work arrays,
 * moves the pieces behind the plane, and points the stage's input at them. first is the number of the
 * run's first triangle. The vertices of the item's input are those after the shape blend and the
 * joints. Returns the count of vertices. */
uint32_t break_up_run(Scene &scene, StageInput &in, uint32_t n, const ZrBreakUp &b, int32_t first) {
    const uint32_t triangles = n - 2, count = triangles * 3;
    std::vector<float> &positions = scene.break_positions, &normals = scene.break_normals;
    std::vector<float> &tex_t = scene.break_tex_t, &colors = scene.break_colors;
    std::vector<uint8_t> &bytes = scene.break_bytes, &indices = scene.break_indices;
    positions.resize(count * 4ull);
    tex_t.resize(count);
    if (in.normals)
        normals.resize(count * 3ull);
    if (in.float_colors)
        colors.resize(count * 4ull);
    else if (in.byte_colors)
        bytes.resize(count * 4ull);
    if (in.normal_indices)
        indices.resize(count);
    const float third = float_bits(0x3eaaaaaau);
    static const float kNothing[3] = {0.0f, 0.0f, 0.0f};
    for (uint32_t t = 0; t < triangles; t++) {
        const float *p[3] = {in.positions + t * 4ull, in.positions + (t + 1) * 4ull, in.positions + (t + 2) * 4ull};
        for (uint32_t k = 0; k < 3; k++) {
            const uint32_t from = t + k, to = t * 3 + k;
            std::memcpy(&positions[to * 4ull], p[k], 4 * sizeof(float));
            tex_t[to] = in.tex_t[from];
            if (in.normals)
                std::memcpy(&normals[to * 3ull], in.normals + from * 3ull, 3 * sizeof(float));
            if (in.float_colors)
                std::memcpy(&colors[to * 4ull], in.float_colors + from * 4ull, 4 * sizeof(float));
            else if (in.byte_colors)
                std::memcpy(&bytes[to * 4ull], in.byte_colors + from * 4ull, 4);
            if (in.normal_indices)
                indices[to] = in.normal_indices[from];
        }
        if (!b.moves)
            continue;
        float c[3];
        for (int k = 0; k < 3; k++)
            c[k] = (p[0][k] * third + p[1][k] * third) + p[2][k] * third;
        /* The plane's value at the centroid, or at the centre for the burst. */
        const float *at = b.mode == ZR_BREAK_UP_BURST ? b.centre : c;
        const float d = ((b.plane[0] * at[0] + b.plane[1] * at[1]) + b.plane[2] * at[2]) + b.plane[3];
        if (std::signbit(d))
            continue;
        const float s = (d * b.inverse_scale) * b.time;
        const float number = static_cast<float>(first - static_cast<int32_t>(t));
        /* The drift turns the corners about the centroid and adds its offset after, the others turn them
         * about the origin and add an offset that holds the centroid. */
        float scale = 1.0f, offset[3] = {0.0f, 0.0f, 0.0f};
        const float *around = kNothing;
        if (b.mode == ZR_BREAK_UP_SWIRL) {
            const float u = d * b.time;
            const float angle = (s * s) * 4.0f + s * 3.0f;
            const float sine = break_up_sine(angle), cosine = break_up_sine(angle + float_bits(0x3fc90fdbu));
            const float k = (s * 5.0f) * b.push + 1.0f;
            const float h[3] = {c[0] - b.centre[0], c[1], c[2] - b.centre[2]};
            offset[0] = ((cosine * k) * h[0] + 0.0f * h[1]) + (sine * k) * h[2];
            offset[1] = h[1] - (0.0f - u * u) * b.push;
            offset[2] = (((0.0f - sine) * k) * h[0] + 0.0f * h[1]) + (cosine * k) * h[2];
            offset[0] = offset[0] + b.centre[0];
            offset[2] = offset[2] + b.centre[2];
        } else {
            const float g = std::fabs(break_up_sine((number + p[0][0]) + p[0][2]));
            if (b.mode == ZR_BREAK_UP_BURST) {
                float h[3] = {c[0] - b.centre[0], c[1] - b.centre[1], c[2] - b.centre[2]};
                const float r = break_up_reciprocal(h);
                const float spread = ((g * 5.0f) + 1.0f) * 2.0f;
                for (int k = 0; k < 3; k++)
                    offset[k] = (((h[k] * r) * s) * spread) * b.push + c[k];
                offset[1] = offset[1] + (0.0f - (s * s) * 4.9f) * b.push;
                scale = g * 2.0f + 1.0f;
            } else {
                const float h[3] = {c[0] - b.centre[0], 0.0f, c[2] - b.centre[2]};
                const float r = break_up_reciprocal(h);
                offset[0] = (((h[0] * 0.5f) * r) * s) * b.push;
                offset[2] = (((h[2] * 0.5f) * r) * s) * b.push;
                offset[1] = (0.0f - (s * s) * 9.8f) * b.sign;
                scale = g * 0.5f + 1.0f;
                around = c;
            }
        }
        for (uint32_t k = 0; k < 3; k++) {
            const uint32_t to = t * 3 + k;
            float from_centre[3], turned[3];
            for (int l = 0; l < 3; l++)
                from_centre[l] = (p[k][l] - c[l]) * scale;
            break_up_turn(b, from_centre, around, turned);
            for (int l = 0; l < 3; l++)
                positions[to * 4ull + l] = turned[l] + offset[l];
            if (in.normals) {
                float normal[3];
                break_up_turn(b, &normals[to * 3ull], kNothing, normal);
                std::memcpy(&normals[to * 3ull], normal, sizeof(normal));
            }
        }
    }
    in.positions = positions.data();
    in.tex_t = tex_t.data();
    if (in.normals)
        in.normals = normals.data();
    if (in.float_colors)
        in.float_colors = colors.data();
    else if (in.byte_colors)
        in.byte_colors = bytes.data();
    if (in.normal_indices)
        in.normal_indices = indices.data();
    in.point_normals = nullptr;
    in.face_normals = nullptr;
    return count;
}

/* The colours of the break-up's pieces (ZrBreakUp), and of the second strip of the routines that
 * have one. */
void break_up_colors(const StageInput &in, uint32_t count, const uint8_t *clip, Zr2dVertex *out,
                     Zr2dVertex *second_out) {
    const ZrLightParams &l = in.lights ? *in.lights : kNoLights;
    const float alpha_scale = in.material_color[3];
    const bool environment = in.six_program == ZR_MATERIAL_PROGRAM_ENVIRONMENT;
    const bool highlight = in.six_program == ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP;
    const float *table = !in.normals && in.normal_indices ? normal_table() : nullptr;
    for (uint32_t i = 0; i < count; i++) {
        if (clip[i]) {
            if (second_out)
                second_out[i] = Zr2dVertex{};
            continue;
        }
        float c[4];
        vertex_color(in, i, c);
        const float *n = in.normals                                                       ? in.normals + i * 3ull
                         : table && in.normal_indices[i] < kNormalTableSize ? table + in.normal_indices[i] * 3ull
                                                                             : nullptr;
        float weight[3] = {0.0f, 0.0f, 0.0f};
        if (n)
            for (int k = 0; k < 3; k++) {
                const float product = dot3(n, l.direction[k]);
                weight[k] = product > 0.0f ? product : 0.0f;
            }
        const float alpha = c[3] * alpha_scale;
        uint32_t rgba = color_byte(alpha, 255.0f) << 24;
        for (int k = 0; k < 3; k++) {
            const float light =
                ((l.color[0][k] * weight[0] + l.color[1][k] * weight[1]) + l.color[2][k] * weight[2]) + l.ambient[k];
            rgba |= color_byte(c[k] * light, 255.0f) << (k * 8);
        }
        out[i].rgba = rgba;
        if (!second_out || !(environment || highlight) || !n)
            continue;
        /* The mirrored camera direction m. */
        const float *p = in.positions + i * 4ull;
        const float t[3] = {l.camera[0] - p[0], l.camera[1] - p[1], l.camera[2] - p[2]};
        const float r = break_up_reciprocal(t);
        const float along = dot3(n, t);
        float m[3];
        for (int k = 0; k < 3; k++) {
            const float a = n[k] * along;
            m[k] = (a * r + a * r) - t[k] * r;
        }
        Zr2dVertex &second = second_out[i];
        second = out[i];
        uint32_t color = color_byte(alpha, 255.0f) << 24;
        if (environment) {
            /* Half the vertex colour, with e = m through the world matrix fitted into the coordinates. */
            for (int k = 0; k < 3; k++)
                color |= color_byte(c[k] * 0.5f, 255.0f) << (k * 8);
            const float *w = in.world;
            float e[2];
            for (int k = 0; k < 2; k++)
                e[k] = (m[0] * w[k] + m[1] * w[3 + k]) + m[2] * w[6 + k];
            const float u = ((e[0] + 1.0f) * 0.5f) * in.second_scale[0];
            const float v = ((e[1] + 1.0f) * 0.5f) * in.second_scale[1];
            second.s = u * in.reflection_u_scale + in.reflection_u_offset;
            second.t = v * in.reflection_v_scale + in.reflection_v_offset;
        } else {
            /* H (S c), with the coordinates of the first layer's scroll in the second layer's scale. */
            float power[3];
            for (int k = 0; k < 3; k++) {
                const float product = dot3(m, l.direction[k]);
                float q = product > 0.0f ? product : 0.0f;
                for (int step = 0; step < in.squarings; step++)
                    q = q * q;
                power[k] = q;
            }
            for (int k = 0; k < 3; k++) {
                const float shine = (l.color[0][k] * power[0] + l.color[1][k] * power[1]) + l.color[2][k] * power[2];
                color |= color_byte((shine * in.specular[k]) * c[k], 255.0f) << (k * 8);
            }
            const float u = (p[3] + in.uv_scroll[0]) * in.second_scale[0];
            const float v = (in.tex_t[i] + in.uv_scroll[1]) * in.second_scale[1];
            second.s = u * in.reflection_u_scale + in.reflection_u_offset;
            second.t = v * in.reflection_v_scale + in.reflection_v_offset;
        }
        second.rgba = color;
    }
}

/* Puts the image of a texture window into a state and gives the mapping of s and t, which
 * count in whole textures, to the image: scale and offset for u, then for v. The image is
 * the part of the texture that the wrap modes reach. A repeated region wraps every
 * coordinate into itself, the other modes address texels from the texture's corner. */
void window_state(const Window &w, ZrImage *image, ZrState &state, float map[4]) {
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.slot = 0;
    state.texture.image = image;
    state.filter_linear = (w.filter >> 5) & 1;
    state.clamp_u = w.wrap_s == kWrapClamp || w.wrap_s == kWrapRegionClamp;
    state.clamp_v = w.wrap_t == kWrapClamp || w.wrap_t == kWrapRegionClamp;
    state.texture_function = static_cast<uint8_t>(w.function & 3);
    state.texture_alpha = w.alpha_from_texture != 0;
    float texture_width = static_cast<float>(1u << (w.log2_width & 15));
    float texture_height = static_cast<float>(1u << (w.log2_height & 15));
    map[0] = texture_width / static_cast<float>(w.width);
    map[2] = texture_height / static_cast<float>(w.height);
    map[1] = w.wrap_s != kWrapRegionRepeat ? -static_cast<float>(w.x) / static_cast<float>(w.width) : 0.0f;
    map[3] = w.wrap_t != kWrapRegionRepeat ? -static_cast<float>(w.y) / static_cast<float>(w.height) : 0.0f;
}

/* The level of detail of a material's texture as the original's rasteriser chose it (ZrGpuTextureLevels,
 * without the view's factor on q): from the whole TEX1 value when it asks for mipmapping (MMIN 2 to 5
 * and MXL above 0) and the image has smaller levels, else none. TEX1 holds LCM in bit 0, MXL in bits 2
 * to 4, MMIN in bits 6 to 8, L in bits 19 and 20 and K, signed with 4 fraction bits, in bits 32 to 43.
 * With MXL 0 the console ignores MMIN and samples level 0 by MMAG, as without levels. Levels past the
 * last one the texture file stores are left out. */
ZrGpuTextureLevels texture_levels(const Window &w, uint32_t image_levels) {
    ZrGpuTextureLevels levels = {};
    const uint32_t lcm = w.filter & 1u, mxl = (w.filter >> 2) & 7u, mmin = (w.filter >> 6) & 7u;
    const uint32_t l = (w.filter >> 19) & 3u;
    if (mmin < 2 || mmin > 5 || mxl == 0 || image_levels == 0)
        return levels;
    const int32_t k = static_cast<int32_t>(w.filter_upper << 20) >> 20;
    levels.k = static_cast<float>(k) / 16.0f;
    levels.scale = lcm ? 0.0f : static_cast<float>(1u << l);
    levels.mode = mmin == 2 || mmin == 4 ? ZR_GPU_LEVELS_NEAREST : ZR_GPU_LEVELS_LINEAR;
    levels.max_level = static_cast<uint8_t>(std::min(mxl, image_levels));
    levels.min_linear = mmin == 4 || mmin == 5 ? 1 : 0;
    return levels;
}


/* ---- The stage on the card ----
 *
 * The records the card's passes read (zr_vstage.h). Every value the processor derives per view,
 * item or run is derived here by the same code and sent as its bits: the card does only what
 * stage_prepare (the shape blend, the joints, the mirror, the copy of the point normals, the
 * normalisation), stage_positions, stage_colors, stage_face_test and stage_assemble do per
 * vertex and per triangle. */

uint32_t card_bits(float v) {
    uint32_t b;
    std::memcpy(&b, &v, 4);
    return b;
}

void card_put(uint32_t *out, const float *values, int count) {
    for (int k = 0; k < count; k++)
        out[k] = card_bits(values[k]);
}

/* A hash of words, for finding a record the frame already has: two lanes of 64 bits, each taking
 * two words a step, so that the multiplications of the lanes overlap. */
uint64_t card_hash(const uint32_t *words, size_t count) {
    const uint64_t k = 0x9E3779B97F4A7C15ull;
    uint64_t a = 0xcbf29ce484222325ull, b = 0x84222325cbf29ce4ull ^ count;
    size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        a = (a ^ (words[i] | static_cast<uint64_t>(words[i + 1]) << 32)) * k;
        b = (b ^ (words[i + 2] | static_cast<uint64_t>(words[i + 3]) << 32)) * k;
        a ^= a >> 29;
        b ^= b >> 29;
    }
    for (; i < count; i++)
        a = (a ^ words[i]) * k;
    return (a ^ (b * k)) ^ ((a ^ b) >> 31);
}

/* The index of a record of count words in a table of such records: the one the table has with
 * the same words, or a new one. */
uint32_t card_record(std::vector<uint32_t> &table, zr_vstage::HashIndex &index, const uint32_t *words, uint32_t count) {
    const uint64_t h = card_hash(words, count);
    const uint32_t known = index.find(h);
    if (known != kNone && std::memcmp(&table[static_cast<size_t>(known) * count], words, count * 4ull) == 0)
        return known;
    const uint32_t at = static_cast<uint32_t>(table.size() / count);
    table.insert(table.end(), words, words + count);
    if (known == kNone)
        index.add(h, at);
    return at;
}

uint32_t card_add_view(zr_vstage::Frame &cf, const ZrViewParams &view) {
    const uint32_t index = static_cast<uint32_t>(cf.views.size() / zr_vstage::kViewWords);
    const size_t at = cf.views.size();
    cf.views.resize(at + zr_vstage::kViewWords);
    uint32_t *w = &cf.views[at];
    card_put(w, view.screen_scale, 3);
    card_put(w + 3, view.screen_offset, 3);
    /* The draw origin as stage_positions takes it, followed by the view's world camera position. */
    w[6] = static_cast<uint32_t>(static_cast<int32_t>(view.draw_origin[0] * 16.0f));
    w[7] = static_cast<uint32_t>(static_cast<int32_t>(view.draw_origin[1] * 16.0f));
    card_put(w + 8, view.camera.position, 3);
    w[11] = 0u;
    return index;
}

/* What an item's record on the card takes beside its StageInput: the choices draw_item makes
 * for the whole item. */
struct CardItem {
    ColorProgram program = kProgramLight;
    bool skinned = false, mirror = false;
    int blend = 0; /* 1 colors, 2 positions and normals */
    int lanes = 4;
    float shape_weight = 0;
    uint32_t joint_mode = 0;
    const float *bones = nullptr;
    uint32_t bone_count = 0;
    bool raw_point_normals = false; /* the rigid ADD highlight programs: see RunPrepare */
};

/* The color program that stage_colors chooses for a strip. */
ColorProgram card_program(uint32_t variant, bool normals) {
    return variant == ZR_VARIANT_VERTEX_COLOR || !normals      ? kProgramLight
           : variant == ZR_VARIANT_SPECULAR                    ? kProgramHighlight
           : variant == ZR_VARIANT_SPECULAR_TWO_STRIPS         ? kProgramTwoStrips
           : variant == ZR_VARIANT_REFLECTION                  ? kProgramReflection
                                                               : kProgramLight;
}

/* Where a run went: the place of its first index in the card's index output, its first vertex,
 * and where its second strip starts among the second vertices (zr_vstage::kNone without one). */
struct CardPlace {
    uint32_t first_index, first, second;
};

/* The list of an item's joint matrices: each matrix goes into the frame's table once, whichever
 * items name it (the blocks of one model take their matrices from one palette). */
uint32_t card_bone_list(zr_vstage::Frame &cf, const float *bones, uint32_t count) {
    const uint32_t list = static_cast<uint32_t>(cf.bone_lists.size());
    for (uint32_t k = 0; k < count; k++) {
        uint32_t words[16];
        std::memcpy(words, bones + k * 16ull, sizeof(words));
        cf.bone_lists.push_back(card_record(cf.bones, cf.bone_index, words, 16));
    }
    return list;
}

/* The light record of lights (null: none), kept once per frame for every item and run that has the
 * same. */
uint32_t card_add_light(zr_vstage::Frame &cf, const ZrLightParams *lights) {
    using namespace zr_vstage;
    const ZrLightParams &l = lights ? *lights : kNoLights;
    uint32_t light[kLightWords] = {};
    for (int k = 0; k < 3; k++) {
        card_put(light + kLightDirection + k * 4, l.direction[k], 4);
        card_put(light + kLightColor + k * 4, l.color[k], 4);
        card_put(light + kLightPointPosition + k * 4, l.point_position[k], 4);
        card_put(light + kLightPointColor + k * 4, l.point_color[k], 4);
    }
    card_put(light + kLightAmbient, l.ambient, 4);
    static const float kOrigin[4] = {0, 0, 0, 0};
    card_put(light + kLightCamera, lights ? lights->camera : kOrigin, 4);
    light[kLightPointCount] = static_cast<uint32_t>(l.point_count);
    light[kLightProgram] = static_cast<uint32_t>(l.program);
    light[kLightFlags] = l.flags;
    /* The field program's emboss routine is the second program's, with the lights 3 to 5. */
    if (l.program == ZR_LIGHT_PROGRAM_SIX_SPLIT || l.program == ZR_LIGHT_PROGRAM_FIELD) {
        for (int k = 0; k < 3; k++) {
            card_put(light + kLightDirectionMore + k * 4, l.direction_more[k], 4);
            card_put(light + kLightColorMore + k * 4, l.color_more[k], 4);
        }
        card_put(light + kLightAmbientLower, l.ambient_lower, 4);
        card_put(light + kLightSplitAxis, l.split_axis, 4);
    }
    return card_record(cf.lights, cf.light_index, light, kLightWords);
}

uint32_t card_add_item(zr_vstage::Frame &cf, const StageInput &in, uint32_t view, uint32_t sides,
                       const CardItem &ci, bool want_motion = true) {
    using namespace zr_vstage;
    const uint32_t index = static_cast<uint32_t>(cf.items.size() / kItemWords);
    const size_t at = cf.items.size();
    cf.items.resize(at + kItemWords, 0);
    if (want_motion)
        cf.previous.push_back(kNone);
    const bool front_programs = in.family == ZR_FAMILY_ADD && in.sides == ZR_SIDES_FRONT;
    const bool camera_valid = in.view && (in.view->camera.flags & ZR_VIEW_CAMERA_VALID) != 0;
    const float cam_y = camera_valid ? in.view->camera.position[1] : 0.0f;
    uint32_t *w = &cf.items[at];
    card_put(w + kItemClip, in.clip_matrix, 16);
    w[kItemView] = view;
    w[kItemFlags] = (in.variant != ZR_VARIANT_VERTEX_COLOR ? kFlagLit : 0u) | (in.fog_off ? kFlagNoFog : 0u) |
                    sides << kFlagSidesShift | (in.fog_constant ? kFlagFogConstant : 0u) |
                    (in.point_lights ? kFlagPointLights : 0u) |
                    (in.family == ZR_FAMILY_ADD_ENV ? kFlagAddSkinned : 0u) | (in.normalize ? kFlagNormalize : 0u) |
                    static_cast<uint32_t>(ci.program) << kFlagProgramShift | (ci.skinned ? kFlagSkinned : 0u) |
                    (ci.mirror ? kFlagMirror : 0u) | static_cast<uint32_t>(ci.blend) << kFlagBlendShift |
                    (ci.lanes == 3 ? kFlagLanes3 : 0u) | (ci.joint_mode & 7u) << kFlagJointShift |
                    (in.family == ZR_FAMILY_ADD ? kFlagAddRigid : 0u) | (front_programs ? kFlagFrontPrograms : 0u) |
                    (ci.raw_point_normals ? kFlagRawPointNormals : 0u) | (in.flat ? kFlagFlat : 0u) |
                    (in.no_clip_test ? kFlagNoClipTest : 0u) | (in.alpha_limit != 128.0f ? kFlagAlpha110 : 0u) |
                    (in.hard_step ? kFlagHardStep : 0u) | (in.projector ? kFlagProjector : 0u) |
                    (in.pixel_light ? kFlagPixelLight : 0u) | (in.alpha_fade ? kFlagAlphaFade : 0u) |
                    (in.plane_drop ? kFlagPlaneDrop : 0u) | (in.facing_drop ? kFlagFacingDrop : 0u) |
                    (in.screen_sample ? kFlagScreenSample : 0u) | (camera_valid ? kFlagCameraValid : 0u);
    card_put(w + kItemWorld, in.world, 12);
    card_put(w + kItemNormalMatrix, in.normal_matrix, 9);
    w[kItemKey] = static_cast<uint32_t>(in.key);
    w[kItemKey + 1] = static_cast<uint32_t>(in.key >> 32);
    card_put(w + kItemCameraY, &cam_y, 1);
    card_put(w + kItemFog, in.fog_params, 4);
    card_put(w + kItemMultiply, in.multiply_color, 4);
    const uint32_t light = card_add_light(cf, in.lights);
    w = &cf.items[at];
    w[kItemLight] = light;
    /* The one fog value per model of the skinned families, as stage_positions converts it. */
    w[kItemFogByte] = clamp_byte(in.fog_value);
    w[kItemFlatColor] = in.flat_color;
    w[kItemExtra] = kNone;
    if (!ci.skinned && !ci.blend && ci.program == kProgramLight && !in.projector && !in.alpha_fade && !in.plane_drop &&
        !in.facing_drop && !in.screen_sample)
        return index;

    /* The extension: the joint matrices, the shape weight, the reflection, the projector. */
    const uint32_t extra = static_cast<uint32_t>(cf.item_extras.size() / kItemExtraWords);
    const size_t xa = cf.item_extras.size();
    cf.item_extras.resize(xa + kItemExtraWords, 0);
    uint32_t *x = &cf.item_extras[xa];
    if (ci.skinned && ci.bones && ci.bone_count) {
        /* An item with the matrices of the item before it takes that item's list. */
        const bool same = cf.last_bone_list != kNone && cf.last_bone_count == ci.bone_count &&
                          std::memcmp(cf.last_bones.data(), ci.bones, ci.bone_count * 64ull) == 0;
        uint32_t list = cf.last_bone_list;
        if (!same) {
            list = card_bone_list(cf, ci.bones, ci.bone_count);
            x = &cf.item_extras[xa];
            cf.last_bone_list = list;
            cf.last_bone_count = ci.bone_count;
            /* The caller's matrices may change after this call: the comparison above reads a copy. */
            cf.last_bones.assign(ci.bones, ci.bones + ci.bone_count * 16ull);
        }
        x[kExtBones] = list;
        x[kExtBoneCount] = ci.bone_count;
    }
    if (ci.blend) {
        const ShapeWeight split = shape_weight_of(ci.shape_weight);
        /* The shift is at least -2^31 and at most 1 (the weight is at most 1). */
        x[kExtShapeShift] = static_cast<uint32_t>(static_cast<int32_t>(split.shift));
        x[kExtShapeFraction] = card_bits(split.f);
        x[kExtShapeRest] = card_bits(split.rest);
    }
    card_put(x + kExtReflectionWindow, in.reflection_window, 4);
    if (in.reflection_rotation) {
        x[kExtRotation] = 1;
        card_put(x + kExtReflectionRotation, in.reflection_rotation, 12);
    }
    if (in.projector) {
        card_put(x + kExtProjector, in.projector, 16);
        card_put(x + kExtProjectionWindow, in.projection_window, 4);
    } else if (in.screen_sample) {
        /* The window of a copy of the picture takes the projector's place. */
        card_put(x + kExtProjectionWindow, in.screen_window, 4);
    }
    if (in.alpha_fade)
        card_put(x + kExtFade, in.alpha_fade, 7);
    if (in.plane_drop)
        card_put(x + kExtPlanes, in.plane_drop, 8);
    if (in.facing_drop)
        card_put(x + kExtFacing, in.facing_drop, 8);
    cf.items[at + kItemExtra] = extra;
    return index;
}

/* The record of the frame before of a card item whose vertices moved (zr_vstage::kPrev): the clip
 * product and the screen of the frame before, and unless pose says the positions before the clip
 * product are this frame's, the joint matrices (in the frame's matrix table with the others), the
 * shape weight and the mirror. */
void card_add_previous(zr_vstage::Frame &cf, uint32_t item, const zr_history::Previous &before, bool pose,
                       const CardItem &ci) {
    using namespace zr_vstage;
    uint32_t r[kPreviousWords] = {};
    card_put(r + kPrevClip, before.clip, 16);
    card_put(r + kPrevScale, before.screen.scale, 2);
    card_put(r + kPrevOffset, before.screen.offset, 2);
    r[kPrevOrigin] = static_cast<uint32_t>(before.screen.origin[0]);
    r[kPrevOrigin + 1] = static_cast<uint32_t>(before.screen.origin[1]);
    r[kPrevFlags] = pose ? kPrevFlagPose : 0u;
    if (!pose) {
        if (before.mirror)
            r[kPrevFlags] |= kPrevFlagMirror;
        if (ci.blend == 2 && before.shape_weight != ci.shape_weight) {
            const ShapeWeight split = shape_weight_of(before.shape_weight);
            r[kPrevFlags] |= kPrevFlagBlend;
            r[kPrevShapeShift] = static_cast<uint32_t>(static_cast<int32_t>(split.shift));
            r[kPrevShapeFraction] = card_bits(split.f);
            r[kPrevShapeRest] = card_bits(split.rest);
        }
        if (ci.skinned && before.bones && before.bone_count) {
            r[kPrevBones] = card_bone_list(cf, before.bones, before.bone_count);
            r[kPrevBoneCount] = before.bone_count;
        }
    }
    cf.previous[item] = static_cast<uint32_t>(cf.previous_records.size() / kPreviousWords);
    cf.previous_records.insert(cf.previous_records.end(), r, r + kPreviousWords);
}

/* The material record of a run: what draw_item derived for it from its material and the item.
 * The runs of an item with the same material have the same record. */
uint32_t card_add_material(zr_vstage::Frame &cf, const StageInput &in) {
    using namespace zr_vstage;
    uint32_t material[kMaterialWords] = {};
    card_put(material + kMatColor, in.material_color, 4);
    const float map[4] = {in.u_scale, in.u_offset, in.v_scale, in.v_offset};
    card_put(material + kMatMap, map, 4);
    card_put(material + kMatSpecular, in.specular, 3);
    material[kMatSquarings] = static_cast<uint32_t>(in.squarings);
    card_put(material + kMatSpecularColor, in.specular_color, 3);
    const float reflection_map[4] = {in.reflection_u_scale, in.reflection_u_offset, in.reflection_v_scale,
                                     in.reflection_v_offset};
    card_put(material + kMatReflectionMap, reflection_map, 4);
    card_put(material + kMatMultiply, in.multiply_color, 4);
    material[kMatReflectionColor] = in.reflection_color;
    /* The six-light and field programs take their lights per material: the run's own record. */
    material[kMatLight] = own_lights(in.lights) ? card_add_light(cf, in.lights) : kNone;
    material[kMatSixProgram] = in.six_program;
    material[kMatFadeSpecular] = in.fade_specular ? 1u : 0u;
    card_put(material + kMatSecondScroll, in.second_scroll, 2);
    card_put(material + kMatScroll, in.uv_scroll, 2);
    card_put(material + kMatSecondScale, in.second_scale, 2);
    card_put(material + kMatDistanceFade, in.distance_fade, 2);
    card_put(material + kMatPoint, in.point, 3);
    card_put(material + kMatEmboss, &in.emboss_scale, 1);
    card_put(material + kMatDepthOffset, &in.depth_offset, 1);
    return card_record(cf.materials, cf.material_index, material, kMaterialWords);
}

/* Adds a run of n vertices from the block's vertex local on, with its material record.
 * second_kind is 1 for the highlight strip of the two-strip programs, 2 for the reflection strip,
 * 3 for the second strip of a routine of the six-light program, 0 without a second strip. */
CardPlace card_add_run(zr_vstage::Frame &cf, uint32_t item, const CardBlock &cb, uint32_t local, uint32_t n,
                       const StageInput &in, uint32_t material_index, uint32_t sides, uint32_t family,
                       uint32_t variant, uint32_t second_kind, bool keep_beyond = false, bool keep_sloped = false) {
    using namespace zr_vstage;
    const uint32_t r = static_cast<uint32_t>(cf.runs.size() / kRunWords);
    const uint32_t first = cf.vertices;
    const size_t at = cf.runs.size();
    cf.runs.resize(at + kRunWords, 0);
    uint32_t *w = &cf.runs[at];
    w[kRunItem] = item;
    w[kRunCount] = n;
    w[kRunFirst] = first;
    w[kRunBlock] = cb.record;
    w[kRunLocal] = local;
    w[kRunMaterial] = material_index;
    const uint32_t face_mode =
        sides == ZR_SIDES_BOTH ? 0u : (in.skinned || cb.face_normals == kNone) ? 2u : 1u;
    w[kRunModes] =
        face_mode | second_kind << 2 | (keep_beyond ? kRunKeepBeyond : 0u) | (keep_sloped ? kRunKeepSloped : 0u);
    w[kRunSecond] = kNone;
    if (second_kind) {
        /* The second vertices lie beside the main ones: the second vertex of main vertex v is v among
         * the second vertices, so that a draw of several runs reads both with one offset. */
        w[kRunSecond] = first;
        cf.seconds = std::max(cf.seconds, first + n);
    }
    while (cf.groups.size() * kGroupSize < first + n)
        cf.groups.push_back(r);
    cf.vertices += n;
    cf.triangles += n - 2;
    cf.run_family.push_back(static_cast<uint8_t>(family));
    cf.run_variant.push_back(static_cast<uint8_t>(variant));
    return {(first - 2 * r) * 3, first, w[kRunSecond]};
}

/* Things the card reports once. */
std::atomic<uint32_t> card_reported{0};
bool card_first_report(uint32_t bit) {
    return (card_reported.fetch_or(bit) & bit) == 0;
}

/* The block record of a block whose arrays lie at the offsets of cb. */
void card_block_record(const CardBlock &cb, uint32_t out[zr_vstage::kBlockWords]) {
    using namespace zr_vstage;
    std::fill(out, out + kBlockWords, 0u);
    out[kBlockPositions] = cb.positions;
    out[kBlockTexT] = cb.tex_t;
    out[kBlockNormals] = cb.normals;
    out[kBlockColors] = cb.colors;
    out[kBlockColorKind] = cb.color_kind;
    out[kBlockFaceNormals] = cb.face_normals;
    out[kBlockJointIndices] = cb.joint_indices;
    out[kBlockJointWeights] = cb.joint_weights;
    out[kBlockMorph] = cb.morph;
    out[kBlockMorphQuadwords] = cb.morph_quadwords;
    out[kBlockNormalIndices] = cb.normal_indices;
    out[kBlockEmboss] = cb.emboss;
}

/* The block's arrays in the card's model arena: copied there at its first draw with the stage on
 * the card, behind the block's record. Null for a block that stays on the processor: one with
 * wide normals, which take the console's arithmetic (ConsoleNumber), in its own normals or in its
 * shape targets, or one the arena has no room for (the reason in kept).
 *
 * A normal stays below 2^32 through the shape blend (a (1 - f) + b f of two such normals, cut
 * toward zero) and the normalisation. Through the joints it would reach 2^32 only with matrix
 * entries near 2^31, which no pose of the game has: the card computes such a normal with host
 * floats where the processor would take the console's arithmetic. The normals of the table are
 * unit vectors. */
CardBlock *card_block(ZrFrame *f, Scene &scene, ZrModel *model, uint32_t index, int *kept) {
    ZrContext *context = zr_frame_context(f);
    zr_vstage::Context *vc = zr_frame_vstage_context(context);
    *kept = ZR_ITEM_STAGE_ROOM;
    if (!vc || model->context != context)
        return nullptr;
    if (model->card.size() != model->blocks.size())
        model->card.resize(model->blocks.size());
    CardBlock &cb = model->card[index];
    if (cb.state != 0) {
        *kept = cb.kept;
        return cb.state == 1 ? &cb : nullptr;
    }
    cb.state = 2;
    cb.kept = ZR_ITEM_STAGE_WIDE;
    *kept = ZR_ITEM_STAGE_WIDE;
    const Block &block = model->blocks[index];
    const uint32_t arrays = block.info.arrays;
    const uint64_t n = block.info.vertex_count;
    const float *normals = (arrays & ZR_ARRAY_NORMALS)
                               ? reinterpret_cast<const float *>(model->section[kSecNormals]) + block.first[0] * 3ull
                               : nullptr;
    if (normals) {
        for (uint64_t i = 0; i < n; i++) {
            if (wide_normal(normals + i * 3)) {
                scene.stats.blocks_refused++;
                zlog_write(log_channel(), ZLOG_INFO,
                           "'%s' of '%s' has wide normals: its vertices stay on the processor", block.info.name,
                           model->info.name);
                return nullptr;
            }
        }
    }
    const bool morph = (arrays & ZR_ARRAY_MORPH) != 0;
    const uint64_t morph_words = morph ? n * block.morph_quadwords * 4ull : 0;
    const float *targets =
        morph ? reinterpret_cast<const float *>(model->section[kSecMorph]) + block.first[7] * 4ull : nullptr;
    if (morph && block.shape_bytes[3] != kShapeColors) {
        for (uint64_t q = 0; q < morph_words / 4; q++) {
            if (wide_normal(targets + q * 4)) {
                scene.stats.blocks_refused++;
                zlog_write(log_channel(), ZLOG_INFO,
                           "'%s' of '%s' has wide shape targets: its vertices stay on the processor", block.info.name,
                           model->info.name);
                return nullptr;
            }
        }
    }
    const bool float_colors = (arrays & ZR_ARRAY_FLOAT_COLORS) != 0;
    const bool byte_colors = !float_colors && (arrays & ZR_ARRAY_BYTE_COLORS);
    const bool face_normals = (arrays & ZR_ARRAY_FACE_NORMALS) != 0;
    const bool skin = (arrays & ZR_ARRAY_SKIN) != 0;
    const bool normal_indices = (arrays & ZR_ARRAY_NORMAL_INDICES) != 0;
    const uint64_t index_words = normal_indices ? (n + 3) / 4 : 0;
    const bool emboss = model->section_count[kSecEmbossVectors] != 0;
    const uint64_t words = zr_vstage::kBlockWords + n * 4 + n + (normals ? n * 3 : 0) +
                           (float_colors ? n * 4 : byte_colors ? n : 0) + (face_normals ? n * 3 : 0) +
                           (skin ? n * 5 : 0) + morph_words + index_words + (emboss ? n * 9 : 0);
    uint64_t offset = 0;
    cb.kept = ZR_ITEM_STAGE_ROOM;
    *kept = ZR_ITEM_STAGE_ROOM;
    if (!zr_vstage::arena_alloc(vc, words, &offset, zr_context_submitted(context))) {
        scene.stats.blocks_refused++;
        if (card_first_report(1))
            zlog_write(log_channel(), ZLOG_WARN,
                       "the card's model arena has no room for '%s' of '%s' (%llu words): such blocks stay on the "
                       "processor",
                       block.info.name, model->info.name, static_cast<unsigned long long>(words));
        return nullptr;
    }
    zr_vstage::Frame &cf = *zr_frame_vstage(f);
    cf.uploads.emplace_back();
    zr_vstage::Upload &u = cf.uploads.back();
    u.offset = offset;
    u.words.assign(words, 0);
    uint64_t cursor = zr_vstage::kBlockWords;
    auto put = [&](const uint8_t *from, uint64_t count) {
        const uint32_t at = static_cast<uint32_t>(offset + cursor);
        std::memcpy(u.words.data() + cursor, from, count * 4);
        cursor += count;
        return at;
    };
    cb.record = static_cast<uint32_t>(offset);
    cb.positions = put(model->section[kSecPositions] + block.first_vertex * 16ull, n * 4);
    cb.tex_t = put(model->section[kSecTexT] + block.first_vertex * 4ull, n);
    if (normals)
        cb.normals = put(model->section[kSecNormals] + block.first[0] * 12ull, n * 3);
    if (float_colors) {
        cb.colors = put(model->section[kSecFloatColors] + block.first[1] * 16ull, n * 4);
        cb.color_kind = 1;
    } else if (byte_colors) {
        cb.colors = put(model->section[kSecByteColors] + block.first[2] * 4ull, n);
        cb.color_kind = (arrays & ZR_ARRAY_BYTE_COLORS_SIGNED) ? 3 : 2;
    }
    if (face_normals)
        cb.face_normals = put(model->section[kSecFaceNormals] + block.first[4] * 12ull, n * 3);
    if (skin) {
        const uint8_t *indices = model->section[kSecJointIndices] + block.first[5] * 4ull;
        cb.joint_indices = put(indices, n);
        cb.joint_weights = put(model->section[kSecJointWeights] + block.first[6] * 16ull, n * 4);
        for (uint64_t i = 0; i < n * 4; i++)
            if (indices[i] != 0xFF)
                cb.max_joint = std::max<uint32_t>(cb.max_joint, indices[i]);
    }
    if (morph) {
        cb.morph = put(reinterpret_cast<const uint8_t *>(targets), morph_words);
        cb.morph_quadwords = block.morph_quadwords;
    }
    if (emboss)
        cb.emboss = put(model->section[kSecEmbossVectors] + block.first_vertex * 36ull, n * 9);
    if (normal_indices) {
        /* One byte per vertex, four to a word: the record holds the byte address. */
        const uint32_t at = static_cast<uint32_t>(offset + cursor);
        std::memcpy(u.words.data() + cursor, model->section[kSecNormalIndices] + block.first[3], n);
        cursor += index_words;
        cb.normal_indices = at * 4;
    }
    card_block_record(cb, u.words.data());
    cb.offset = offset;
    cb.words = words;
    cb.state = 1;
    cb.kept = ZR_ITEM_STAGE_CARD;
    *kept = ZR_ITEM_STAGE_CARD;
    cf.arena_words = std::max(cf.arena_words, zr_vstage::arena_size_words(vc));
    scene.stats.blocks_on_card++;
    scene.stats.card_upload_bytes += words * 4;
    return &cb;
}

/* What the vertices of a run go through before stage_positions, as draw_item gives it. */
struct RunPrepare {
    const float *targets = nullptr; /* the run's shape targets */
    bool blend_colors = false, blend_shape = false;
    float shape_weight = 0;
    int shape_lanes = 4;
    bool skinned = false;
    const uint8_t *joint_indices = nullptr;
    const float *joint_weights = nullptr;
    uint32_t joint_mode = 0;
    const float *bones = nullptr;
    uint32_t bone_count = 0;
    bool mirror = false, raw_point_normals = false;
};

/* The shape blend, the joints with the mirror, the copy of the normals that the point lights of
 * the rigid ADD highlight programs see, and the normalisation, for the n vertices of a run. The
 * arrays of in then point at the results in the scene's work arrays. Returns the number of
 * joint references to a matrix that the item did not give. */
uint32_t stage_prepare(Scene &scene, StageInput &in, uint32_t n, const RunPrepare &rp) {
    uint32_t bad_joints = 0;
    /* The shape blend replaces the colors, or the positions with s and then the normals with
     * t, by the blended targets. */
    if (rp.blend_colors) {
        scene.colors.resize(n * 4ull);
        for (uint32_t i = 0; i < n; i++)
            vertex_color(in, i, &scene.colors[i * 4ull]);
        stage_shape_blend(rp.targets, n, rp.shape_weight, rp.shape_lanes, scene.colors.data());
        in.float_colors = scene.colors.data();
    } else if (rp.blend_shape) {
        scene.blend.resize(n * 8ull);
        for (uint32_t i = 0; i < n; i++) {
            std::memcpy(&scene.blend[i * 4ull], in.positions + i * 4ull, 4 * sizeof(float));
            float *normal = &scene.blend[(n + i) * 4ull];
            if (in.normals)
                std::memcpy(normal, in.normals + i * 3ull, 3 * sizeof(float));
            else
                normal[0] = normal[1] = normal[2] = 0.0f;
            normal[3] = in.tex_t[i];
        }
        stage_shape_blend(rp.targets, n * 2, rp.shape_weight, rp.shape_lanes, scene.blend.data());
        in.positions = scene.blend.data();
        const float *blended = scene.blend.data() + n * 4ull;
        scene.tex_t.resize(n);
        for (uint32_t i = 0; i < n; i++)
            scene.tex_t[i] = blended[i * 4ull + 3];
        in.tex_t = scene.tex_t.data();
        if (in.normals) {
            scene.normals.resize(n * 3ull);
            for (uint32_t i = 0; i < n; i++)
                std::memcpy(&scene.normals[i * 3ull], blended + i * 4ull, 3 * sizeof(float));
            in.normals = scene.normals.data();
        }
    }
    if (rp.skinned) {
        scene.positions.resize(n * 4ull);
        /* Blended normals already live in scene.normals, which then has this size. The sum can
         * be written in place: each vertex is read before it is written. */
        scene.normals.resize(n * 3ull);
        bad_joints += stage_skin(in.positions, in.normals, rp.joint_indices, rp.joint_weights, n, rp.joint_mode,
                                 rp.bones, rp.bone_count, scene.positions.data(), scene.normals.data());
        if (rp.mirror)
            for (uint32_t i = 0; i < n; i++)
                scene.positions[i * 4ull + 1] = 0.0f - scene.positions[i * 4ull + 1];
        in.positions = scene.positions.data();
        if (in.normals)
            in.normals = scene.normals.data();
    }
    in.point_normals = nullptr;
    if (rp.raw_point_normals && in.normals) {
        scene.point_normals.assign(in.normals, in.normals + n * 3ull);
        in.point_normals = scene.point_normals.data();
    }
    if (in.normalize && in.normals) {
        if (in.normals != scene.normals.data()) {
            scene.normals.assign(in.normals, in.normals + n * 3ull);
            in.normals = scene.normals.data();
        }
        stage_normalize(scene.normals.data(), n);
    }
    return bad_joints;
}

/* Whether the joints, the shape weight and the mirror of the frame before are this frame's, so
 * that the positions before the clip product are the same. */
bool same_pose(const zr_history::Previous &before, const zr_history::Inputs &now) {
    return before.shape_weight == now.shape_weight && before.mirror == now.mirror &&
           before.bone_count == now.bone_count &&
           (before.bone_count == 0 || before.bones == now.bones ||
            std::memcmp(before.bones, now.bones, before.bone_count * 16ull * sizeof(float)) == 0);
}

/* The position of each vertex of a run in the frame before (ZrGpuMotion), for the motion output.
 * The vertices of an item without inputs of the frame before, or whose vertices did not move,
 * have none (q 0), so that their motion is zero, and so has a vertex outside the clip volume.
 * The others go through the position steps of the stage again with the inputs of the frame
 * before: the shape blend of the positions, the joints and the mirror, the clip product, the
 * divide and the screen, without the cut to sixteenths, in plain floats. A vertex behind the
 * camera of the frame before (w 0 or less) has none.
 *
 * The position given is where the vertex is drawn now plus the difference between the two
 * positions with their fraction, so that the motion does not take in the cut of this frame's
 * position to sixteenths of a pixel. raw: the run's positions as the twin has them. now_xy: this
 * frame's positions with their fraction (stage_positions). drawn_xy: those the frame draws in
 * place of the strip's sixteenths, or null. */
void stage_previous(Scene &scene, const zr_history::Previous &before, bool pose, const StageInput &in,
                    const RunPrepare &rp, const float *raw, uint32_t n, const float *now_xy, const float *drawn_xyz,
                    ZrGpuSurface *out) {
    if (before.kind != zr_history::kMoved) {
        for (uint32_t i = 0; i < n; i++)
            out[i].previous = ZrGpuMotion{0.0f, 0.0f, 0.0f};
        return;
    }
    /* The positions before the clip product. */
    const float *p = in.positions;
    if (!pose) {
        const float *shaped = raw;
        if (rp.blend_shape && before.shape_weight == rp.shape_weight) {
            shaped = scene.blend.data();
        } else if (rp.blend_shape) {
            scene.previous_blend.assign(raw, raw + n * 4ull);
            stage_shape_blend(rp.targets, n, before.shape_weight, rp.shape_lanes, scene.previous_blend.data(), n * 2);
            shaped = scene.previous_blend.data();
        }
        p = shaped;
        if (rp.skinned) {
            scene.previous_positions.resize(n * 4ull);
            stage_skin(shaped, nullptr, rp.joint_indices, rp.joint_weights, n, rp.joint_mode, before.bones,
                       before.bone_count, scene.previous_positions.data(), nullptr);
            if (before.mirror)
                for (uint32_t i = 0; i < n; i++)
                    scene.previous_positions[i * 4ull + 1] = 0.0f - scene.previous_positions[i * 4ull + 1];
            p = scene.previous_positions.data();
        }
    }
    const float *m = before.clip;
    const float origin_x = static_cast<float>(before.screen.origin[0]) * 0.0625f;
    const float origin_y = static_cast<float>(before.screen.origin[1]) * 0.0625f;
    for (uint32_t i = 0; i < n; i++) {
        out[i].previous = ZrGpuMotion{0.0f, 0.0f, 0.0f};
        if (scene.clip[i] || scene.strip[i].q == 0.0f)
            continue;
        const float *v = p + i * 4ull;
        const float x = ((m[0] * v[0] + m[4] * v[1]) + m[8] * v[2]) + m[12];
        const float y = ((m[1] * v[0] + m[5] * v[1]) + m[9] * v[2]) + m[13];
        const float w = ((m[3] * v[0] + m[7] * v[1]) + m[11] * v[2]) + m[15];
        if (!(w > 0.0f))
            continue;
        const float q = 1.0f / w;
        const float sx = std::clamp(x * q * before.screen.scale[0] + before.screen.offset[0], -16777216.0f, 16777216.0f);
        const float sy = std::clamp(y * q * before.screen.scale[1] + before.screen.offset[1], -16777216.0f, 16777216.0f);
        if (std::isnan(sx) || std::isnan(sy))
            continue;
        const float drawn_x = drawn_xyz[i * 3];
        const float drawn_y = drawn_xyz[i * 3 + 1];
        out[i].previous.x = drawn_x + ((sx - origin_x) - now_xy[i * 2]);
        out[i].previous.y = drawn_y + ((sy - origin_y) - now_xy[i * 2 + 1]);
        out[i].previous.q = q;
    }
}

/* The block's world matrix as stage_surface and the card take it (StageInput.world): rows 0 to 3
 * without lane w, the identity for null. And the matrix that takes its normals into the world:
 * the transpose of the inverse of its upper 3 x 3, here the matrix of its cofactors times the sign
 * of its determinant, which differs from it by a positive scale that the normalisation after it
 * removes, and which a matrix without an inverse has too. */
void surface_matrices(const float *m, float world[12], float normal[9]) {
    static const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (!m)
        m = kIdentity;
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 3; c++)
            world[r * 3 + c] = m[r * 4 + c];
    double a[3][3];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            a[r][c] = m[r * 4 + c];
    double cofactor[3][3];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            const int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
            cofactor[r][c] = a[r1][c1] * a[r2][c2] - a[r1][c2] * a[r2][c1];
        }
    const double det = a[0][0] * cofactor[0][0] + a[0][1] * cofactor[0][1] + a[0][2] * cofactor[0][2];
    const double sign = det < 0.0 ? -1.0 : 1.0;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            normal[r * 3 + c] = static_cast<float>(cofactor[r][c] * sign);
}

/* A lane of a unit vector as a signed 16-bit fraction. */
int16_t snorm16(float v) {
    const float clamped = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v;
    return static_cast<int16_t>(std::lround(clamped * 32767.0f));
}

/* The vertex color c of a vertex lit per pixel as ZrGpuSurface.base_color takes it: each lane
 * rounded to the nearest whole number and held to 0 to 255. Colors of whole numbers in that range,
 * as byte colors are, come through exactly. */
uint32_t pixel_light_color(const float c[4]) {
    uint32_t out = 0;
    for (int k = 0; k < 3; k++) {
        const float v = c[k];
        const uint32_t lane = !(v > 0.0f) ? 0u : v >= 254.5f ? 255u : static_cast<uint32_t>(v + 0.5f);
        out |= lane << (k * 8);
    }
    return out;
}

/* The color before light of a vertex (ZrGpuSurface.base_color), 128 for 1.0 as the vertex colors:
 * what the texture function takes in place of the lit color for the base color output.
 *   lit programs          the vertex color c times the material color times the multiply color,
 *                         that is c times the factor of the directional light D (vertex_program):
 *                         the light itself (the sums of the lights and the ambient, the highlights
 *                         and the point lights) is left out
 *   vertex color programs 128 times the multiply color: the map's vertex colors are its light
 *   flat colors           128
 *   lit per pixel         the vertex color c, rounded (pixel_light_color)
 * Lanes above 255 are cut to 255, below 0 to 0. Lane w is 255 for the lit programs and 0 for the
 * others, whose light is painted or flat: the class of the surface that the base color output's
 * alpha gives (1 or 0.5). */
uint32_t base_color(const StageInput &in, uint32_t i) {
    if (in.flat)
        return 0x808080u;
    float c[4];
    vertex_color(in, i, c);
    if (in.pixel_light)
        return pixel_light_color(c) | 0xFF000000u;
    const bool lit = in.variant != ZR_VARIANT_VERTEX_COLOR;
    uint32_t out = lit ? 0xFF000000u : 0u;
    for (int k = 0; k < 3; k++) {
        const float v = lit ? c[k] * in.material_color[k] : 128.0f * in.multiply_color[k];
        const uint32_t lane = !(v > 0.0f) ? 0u : v >= 255.0f ? 255u : static_cast<uint32_t>(v);
        out |= lane << (k * 8);
    }
    return out;
}

/* Where each vertex of a run lies in the world and which way its surface faces there
 * (ZrGpuSurface.world and .normal), from its position and its normal after the shape blend, the
 * joints and the mirror (which turns the normal's y over with the position's): the position
 * through the world matrix, the normal through the matrix of the normals and brought to length 1
 * in plain floats. A block without normals takes the direction of the table its normal indices
 * name (ZR_GPU_NORMAL_TABLE), one without either has none. Then its color before light
 * (base_color) and the item's key as the identity. A vertex outside the clip volume gets zeros: it
 * is never drawn. This computes nothing that the picture takes. */
void stage_surface(const StageInput &in, uint32_t n, const uint8_t *clip, bool mirror, ZrGpuSurface *out) {
    const float *w = in.world, *nm = in.normal_matrix;
    const float *table = !in.normals && in.normal_indices ? normal_table() : nullptr;
    for (uint32_t i = 0; i < n; i++) {
        ZrGpuSurface &o = out[i];
        o.world[0] = o.world[1] = o.world[2] = 0.0f;
        o.normal[0] = o.normal[1] = o.normal[2] = o.normal[3] = 0;
        std::memset(o.base_color, 0, sizeof(o.base_color));
        o.id[0] = o.id[1] = 0;
        if (clip[i])
            continue;
        const uint32_t base = base_color(in, i);
        std::memcpy(o.base_color, &base, sizeof(base));
        o.id[0] = static_cast<uint32_t>(in.key);
        o.id[1] = static_cast<uint32_t>(in.key >> 32);
        const float *p = in.positions + i * 4ull;
        for (int c = 0; c < 3; c++)
            o.world[c] = ((p[0] * w[c] + p[1] * w[3 + c]) + p[2] * w[6 + c]) + w[9 + c];
        const float *source = nullptr;
        int16_t kind = ZR_GPU_NORMAL_VERTEX;
        if (in.normals) {
            source = in.normals + i * 3ull;
        } else if (table && in.normal_indices[i] < kNormalTableSize) {
            source = table + in.normal_indices[i] * 3ull;
            kind = ZR_GPU_NORMAL_TABLE;
        }
        if (!source)
            continue;
        const float v[3] = {source[0], mirror ? -source[1] : source[1], source[2]};
        float t[3];
        for (int c = 0; c < 3; c++)
            t[c] = (v[0] * nm[c] + v[1] * nm[3 + c]) + v[2] * nm[6 + c];
        const float square = (t[0] * t[0] + t[1] * t[1]) + t[2] * t[2];
        if (!(square > 0.0f) || !std::isfinite(square))
            continue;
        const float scale = 1.0f / std::sqrt(square);
        for (int c = 0; c < 3; c++)
            o.normal[c] = snorm16(t[c] * scale);
        o.normal[3] = kind;
    }
}

/* The number the shadow map holds for an object (ZrDrawItem.owner): its place among the frame's
 * casters plus 1, 0 for none or for an object that casts nothing in the frame. */
uint32_t shadow_owner_number(const Scene::ShadowPass &sp, uint32_t owner) {
    if (owner == 0)
        return 0;
    for (size_t k = 0; k < sp.owners.size(); k++)
        if (sp.owners[k] == owner)
            return static_cast<uint32_t>(k + 1);
    return 0;
}

/* The lighting record of an item lit per pixel, without the terms of its runs (lighting_run): the
 * directions and the places of the item's light set in the world, the colors as the item's programs
 * take them (ZrDrawItem.lights: a block that the caller lights with an ambient of 1 alone keeps
 * that), and the camera brought from the part's space into the world. P is computed in the part's
 * space by the vertex program, where distances are those of the world over the scale of the world
 * matrix: the record's scale is the cube root of its determinant. */
void lighting_item(const StageInput &in, const ZrSceneLightSet &set, ZrGpuLighting &out) {
    out = ZrGpuLighting{};
    const ZrLightParams &l = *in.lights;
    for (int k = 0; k < 3; k++) {
        const float *d = set.direction[k];
        const float square = (d[0] * d[0] + d[1] * d[1]) + d[2] * d[2];
        const float scale = square > 0.0f ? 1.0f / std::sqrt(square) : 0.0f;
        for (int c = 0; c < 3; c++) {
            out.direction[k][c] = d[c] * scale;
            out.color[k][c] = l.color[k][c];
            out.point_position[k][c] = set.point_position[k][c];
            out.point_color[k][c] = l.point_color[k][c];
        }
    }
    for (int c = 0; c < 3; c++)
        out.ambient[c] = l.ambient[c];
    const float *w = in.world;
    const double det =
        static_cast<double>(w[0]) * (static_cast<double>(w[4]) * w[8] - static_cast<double>(w[5]) * w[7]) -
        static_cast<double>(w[1]) * (static_cast<double>(w[3]) * w[8] - static_cast<double>(w[5]) * w[6]) +
        static_cast<double>(w[2]) * (static_cast<double>(w[3]) * w[7] - static_cast<double>(w[4]) * w[6]);
    out.material[3] = static_cast<float>(std::cbrt(std::fabs(det)));
    for (int c = 0; c < 3; c++)
        out.camera[c] = ((l.camera[0] * w[c] + l.camera[1] * w[3 + c]) + l.camera[2] * w[6 + c]) + w[9 + c];
    out.camera[3] = 1.0f;
    out.flags = (in.point_lights ? ZR_GPU_LIGHT_POINTS : 0u) |
                (in.family == ZR_FAMILY_ADD ? ZR_GPU_LIGHT_ADD_RIGID : 0u) |
                (in.family == ZR_FAMILY_ADD_ENV ? ZR_GPU_LIGHT_ADD_SKINNED : 0u) |
                (in.family == ZR_FAMILY_ADD && in.sides == ZR_SIDES_FRONT ? ZR_GPU_LIGHT_FRONT : 0u);
    out.point_count =
        in.point_lights ? static_cast<uint32_t>(std::clamp(std::min(l.point_count, set.point_count), 0, 3)) : 0u;
}

/* The lights of the six-light program of a run lit per pixel (in.lights, the run's own) in its
 * item's lighting record: the item's lights brought from the part's space into the world. The
 * vertex stage takes n . L in the part's space, which is n . (L W) in the world for the world
 * normal n of the normal matrix (the transpose of W's inverse). Through a turn and an even scale s
 * that is the unit world normal times L W / s, with the normals of the file at length 1: the
 * directions and the split axis are written as L W / s. The point lights as in lighting_item. The
 * shadow flags of the record stay. */
void lighting_six(const StageInput &in, ZrGpuLighting &out) {
    const ZrLightParams &l = *in.lights;
    const float *w = in.world;
    const double det =
        static_cast<double>(w[0]) * (static_cast<double>(w[4]) * w[8] - static_cast<double>(w[5]) * w[7]) -
        static_cast<double>(w[1]) * (static_cast<double>(w[3]) * w[8] - static_cast<double>(w[5]) * w[6]) +
        static_cast<double>(w[2]) * (static_cast<double>(w[3]) * w[7] - static_cast<double>(w[4]) * w[6]);
    const float scale = static_cast<float>(std::cbrt(std::fabs(det)));
    const float inverse = scale > 0.0f ? 1.0f / scale : 0.0f;
    auto direction = [&](const float *d, float *to) {
        for (int c = 0; c < 3; c++)
            to[c] = ((d[0] * w[c] + d[1] * w[3 + c]) + d[2] * w[6 + c]) * inverse;
        to[3] = 0.0f;
    };
    auto point = [&](const float *p, float *to) {
        for (int c = 0; c < 3; c++)
            to[c] = ((p[0] * w[c] + p[1] * w[3 + c]) + p[2] * w[6 + c]) + w[9 + c];
        to[3] = 1.0f;
    };
    for (int k = 0; k < 3; k++) {
        direction(l.direction[k], out.direction[k]);
        direction(l.direction_more[k], out.direction_more[k]);
        point(l.point_position[k], out.point_position[k]);
        for (int c = 0; c < 4; c++) {
            out.color[k][c] = l.color[k][c];
            out.color_more[k][c] = l.color_more[k][c];
            out.point_color[k][c] = l.point_color[k][c];
        }
    }
    direction(l.split_axis, out.split_axis);
    for (int c = 0; c < 4; c++) {
        out.ambient[c] = l.ambient[c];
        out.ambient_lower[c] = l.ambient_lower[c];
    }
    point(l.camera, out.camera);
    out.material[3] = scale;
    /* The field program: the lights 0 to 2 and the ambient, without point lights. */
    const bool field = l.program == ZR_LIGHT_PROGRAM_FIELD;
    const bool points = in.point_lights && !field;
    out.flags = (out.flags & (ZR_GPU_LIGHT_SHADOW | ZR_GPU_LIGHT_SHADOW_SHARE)) |
                (field ? ZR_GPU_LIGHT_FIELD : ZR_GPU_LIGHT_SIX_SPLIT) | (points ? ZR_GPU_LIGHT_POINTS : 0u);
    out.point_count = points ? static_cast<uint32_t>(std::clamp(l.point_count, 0, 3)) : 0u;
}

/* The terms of a run in its item's lighting record, as stage_colors takes them: the material color
 * times the multiply color, the specular terms and the program. */
void lighting_run(const StageInput &in, uint32_t program, ZrGpuLighting &out) {
    for (int c = 0; c < 3; c++) {
        out.material[c] = in.material_color[c];
        out.specular[c] = in.specular[c];
        out.specular_color[c] = in.specular_color[c];
    }
    out.program = program;
    out.squarings = static_cast<uint32_t>(in.squarings);
}

/* Whether a vertex of the run has a wide normal (see ConsoleNumber), whose light only the vertex
 * stage's arithmetic gives. */
bool run_has_wide_normal(const StageInput &in, uint32_t n) {
    for (uint32_t i = 0; in.normals && i < n; i++)
        if (wide_normal(in.normals + i * 3ull))
            return true;
    return false;
}

/* The state of a run's second strip: the highlight strip, or the reflection strip with the
 * state its set-up gave. */
ZrState second_strip_state(bool reflect, const ZrState &state, const ZrState &reflection_state,
                           const ZrHighlightParams *extra) {
    if (reflect)
        return reflection_state;
    ZrState second;
    if (extra && extra->highlight_state) {
        second = *extra->highlight_state;
    } else {
        second = state;
        second.blend = ZR_BLEND_FIXED_ADD;
        second.fixed_alpha = 0x80;
        second.depth_write = 0;
    }
    second.texture = ZrTextureRef{};
    return second;
}

/* The share of a reflection strip, 255 for all of it, that the reflect output gives its surface
 * (ZR_GPU_OUTPUT_REFLECT): the factor its blend adds the strip's color by, FIX for the fixed forms
 * and the alpha of the strip's color otherwise (alpha, 128 for 1.0), 0 for a strip that adds
 * nothing. The strip's texture is a stylised map of an environment, so its texels say nothing of how
 * much the surface mirrors; the factor is what the original chose for it. */
int reflection_share(const ZrState &second, uint32_t color) {
    if (!(second.color_mask & ZR_WRITE_RGB) ||
        (second.alpha_test == ZR_ATEST_NEVER && second.alpha_fail == ZR_AFAIL_KEEP))
        return 0;
    int factor = 0;
    switch (second.blend) {
    case ZR_BLEND_FIXED:
    case ZR_BLEND_FIXED_ADD: factor = second.fixed_alpha; break;
    case ZR_BLEND_NORMAL:
    case ZR_BLEND_ADD: factor = color ? static_cast<int>(color >> 24) : 128; break;
    case ZR_BLEND_NONE: factor = 128; break;
    default: return 0;
    }
    return std::clamp(factor * 255 / 128, 0, 255);
}

void fill_record(ZrSceneItemRecord &record, const ZrDrawItem &item) {
    record = ZrSceneItemRecord{};
    record.key = item.key;
    record.block = item.block;
    record.family = item.family;
    record.variant = item.variant;
    record.pass = item.pass;
    record.sides = item.sides;
    record.flags = item.flags;
    record.blend = item.state.blend;
    record.role = item.role;
    record.light_set = item.light_set;
    record.image = ZR_IMAGE_NONE;
    if (item.texture_set) {
        record.has_texture_set = 1;
        zr_texture_set_key(item.texture_set, record.texture_set_key);
    }
}

/* ---- The alpha range of a strip drawn from the card's output ----
 *
 * The frame service leaves out a variant of an alpha-tested state that cannot reach a pixel,
 * from the range of the vertex alphas (draws_nothing of zr_frame.cpp). The vertices of a strip
 * on the card are not known when the frame is built, so draw_item gives a range that holds every
 * alpha byte the card's stage can write for the strip. The alpha of vertex_program (and of
 * vstage_vertices.wgsl, which follows it) comes from these paths alone, c being the vertex
 * color's alpha:
 *   flat colors (drop shadow, silhouette for up to four joints)   the flat color's alpha byte
 *   vertex color program          color_byte(c times the multiply alpha, 255)
 *   lit programs                  color_byte(c times the material alpha, alpha limit), the material
 *                                 alpha taken as min(alpha, 1) in the rigid ADD highlight program
 *                                 (not in the front face programs). The limit is 128, 110 in the
 *                                 silhouette
 *   highlight strip               color_byte(c, 128), 128 in the rigid ADD front face programs
 *   reflection strip              the reflection color's alpha byte
 * The point lights, the hard step, the fog, the joints, the mirror and the shape blend of
 * positions and normals do not touch the alpha. The shape blend of colors does: its strips get
 * no range, nor do the second strips of flat colors (the card writes 0 for the highlight and the
 * reflection color for the reflection there, the processor leaves both unwritten).
 *
 * c ranges over the vertex alphas of the run, kept with the model. A vertex outside the clip
 * volume is written with an alpha of 0 on both paths, but every triangle that has one is
 * dropped, so it reaches no pixel and is not part of the range. */

/* The lowest and highest vertex color alpha of a run (128 without colors). False when one is
 * not a finite number. */
bool card_run_alpha(ZrModel *model, uint32_t run_index, const StageInput &in, uint32_t n, double *c_low,
                    double *c_high) {
    *c_low = *c_high = 128.0;
    if (!in.float_colors && !in.byte_colors)
        return true;
    if (model->run_alpha.size() != model->runs.size() * 2)
        model->run_alpha.assign(model->runs.size() * 2, std::nanf(""));
    float *kept = &model->run_alpha[run_index * 2ull];
    if (std::isnan(kept[0])) {
        float low = INFINITY, high = -INFINITY;
        bool finite = true;
        for (uint32_t i = 0; i < n; i++) {
            float c[4];
            vertex_color(in, i, c);
            finite = finite && std::isfinite(c[3]);
            low = std::min(low, c[3]);
            high = std::max(high, c[3]);
        }
        /* A run with a value that is not a finite number keeps -infinity to infinity. */
        kept[0] = finite ? low : -INFINITY;
        kept[1] = finite ? high : INFINITY;
    }
    *c_low = kept[0];
    *c_high = kept[1];
    return std::isfinite(*c_low) && std::isfinite(*c_high);
}

/* The range of the alpha bytes of a run's strip on the card, 0 to 255 when none is known. second
 * is the run's second strip, reflect when that is the reflection strip. margin as in
 * zr_scene_alpha_product, for the products. */
void card_alpha_range(ZrModel *model, uint32_t run_index, const StageInput &in, uint32_t n, ColorProgram program,
                      bool blend_colors, bool second, bool reflect, int margin, int *low, int *high) {
    *low = 0;
    *high = 255;
    if (in.flat) {
        if (!second)
            *low = *high = static_cast<int>(in.flat_color >> 24);
        return;
    }
    if (second && reflect) {
        *low = *high = static_cast<int>(in.reflection_color >> 24);
        return;
    }
    if (second && program == kProgramEmboss) {
        *low = *high = 128;
        return;
    }
    const bool front_programs = in.family == ZR_FAMILY_ADD && in.sides == ZR_SIDES_FRONT;
    const bool lit = in.variant != ZR_VARIANT_VERTEX_COLOR;
    if (second && (!lit || program != kProgramTwoStrips))
        return;
    if (second && front_programs) {
        *low = *high = 128;
        return;
    }
    double c_low, c_high;
    if (blend_colors || in.alpha_fade || in.distance_fade[1] != 0.0f ||
        !card_run_alpha(model, run_index, in, n, &c_low, &c_high))
        return;
    if (second) {
        /* color_byte of c itself: no product to round. */
        zr_scene_alpha_product(1.0, c_low, c_high, 128.0, 0, low, high);
    } else if (!lit) {
        zr_scene_alpha_product(in.multiply_color[3], c_low, c_high, 255.0, margin, low, high);
    } else {
        float k = in.material_color[3];
        if (in.family == ZR_FAMILY_ADD && !front_programs && program == kProgramHighlight)
            k = lane_min(k, 1.0f);
        /* The field program holds its alpha to 255. */
        const bool field = in.lights && in.lights->program == ZR_LIGHT_PROGRAM_FIELD && program != kProgramEmboss;
        zr_scene_alpha_product(k, c_low, c_high, field ? 255.0f : in.alpha_limit, margin, low, high);
    }
}

/* The check of the ranges (zr_scene_alpha_check_enable). */
std::atomic<int> alpha_check_state{-1}; /* -1 not read from the environment yet */
std::atomic<uint64_t> alpha_check_strips{0}, alpha_check_vertices{0}, alpha_check_outside{0}, alpha_check_left_out{0},
    alpha_check_left_out_outside{0};

void alpha_check_report() {
    std::fprintf(stderr,
                 "card alpha check: %llu strips, %llu vertices, %llu strips with an alpha outside their range, %llu "
                 "variants left out, "
                 "%llu of them on such strips\n",
                 static_cast<unsigned long long>(alpha_check_strips.load()),
                 static_cast<unsigned long long>(alpha_check_vertices.load()),
                 static_cast<unsigned long long>(alpha_check_outside.load()),
                 static_cast<unsigned long long>(alpha_check_left_out.load()),
                 static_cast<unsigned long long>(alpha_check_left_out_outside.load()));
}

bool alpha_check_on() {
    int state = alpha_check_state.load(std::memory_order_relaxed);
    if (state < 0) {
        /* Switched on from the environment, the totals are written when the program ends. */
        const char *value = std::getenv("ZOHAR_CARD_ALPHA_CHECK");
        state = value && value[0] == '1' ? 1 : 0;
        alpha_check_state.store(state, std::memory_order_relaxed);
        if (state == 1)
            std::atexit(alpha_check_report);
    }
    return state == 1;
}

/* Runs a card run through the processor's stage and compares the alphas of its vertices inside
 * the clip volume with the ranges its draws gave (range[0] and [1] the strip's, [2] and [3] the
 * second strip's). left_out holds the variants each draw left out. */
void alpha_check_run(Scene &scene, const StageInput &card_in, uint32_t n, const RunPrepare &prepare, bool two_strips,
                     bool reflect, const int range[4], const int left_out[2], const ZrModel *model) {
    StageInput in = card_in;
    stage_prepare(scene, in, n, prepare);
    scene.strip.assign(n, Zr2dVertex{});
    scene.clip.resize(n);
    scene.highlight.assign(n, 0);
    scene.second.assign(n, Zr2dVertex{});
    stage_positions(in, n, scene.strip.data(), scene.clip.data());
    stage_colors(in, n, scene.clip.data(), scene.strip.data(), two_strips ? scene.highlight.data() : nullptr,
                 reflect ? scene.second.data() : nullptr);
    const int strips = two_strips || reflect ? 2 : 1;
    for (int s = 0; s < strips; s++) {
        int outside = 0, first_alpha = -1;
        uint64_t inside = 0;
        for (uint32_t i = 0; i < n; i++) {
            if (scene.clip[i])
                continue;
            inside++;
            const uint32_t rgba = s == 0 ? scene.strip[i].rgba : reflect ? scene.second[i].rgba : scene.highlight[i];
            const int alpha = static_cast<int>(rgba >> 24);
            if (alpha < range[s * 2] || alpha > range[s * 2 + 1]) {
                outside++;
                if (first_alpha < 0)
                    first_alpha = alpha;
            }
        }
        alpha_check_strips.fetch_add(1, std::memory_order_relaxed);
        alpha_check_vertices.fetch_add(inside, std::memory_order_relaxed);
        alpha_check_left_out.fetch_add(static_cast<uint64_t>(left_out[s]), std::memory_order_relaxed);
        if (outside) {
            alpha_check_outside.fetch_add(1, std::memory_order_relaxed);
            alpha_check_left_out_outside.fetch_add(static_cast<uint64_t>(left_out[s]), std::memory_order_relaxed);
            zlog_write(log_channel(), ZLOG_WARN,
                       "card alpha range %d to %d of a %s strip of '%s' misses %d vertices (alpha %d), %d variants "
                       "left out",
                       range[s * 2], range[s * 2 + 1],
                       s == 0    ? "first"
                       : reflect ? "reflection"
                                 : "highlight",
                       model->info.name, outside, first_alpha, left_out[s]);
        }
    }
}

/* Draws one item: every run of its block through the vertex stage. */
/* ---- An item's set-up, kept for the pictures of a logic frame ----
 *
 * A game that draws more pictures than logic frames draws its items again for every picture, and
 * between two pictures of one logic frame little of an item changes: the matrices of its part and
 * joints, the lights brought into its space, the fog, the scroll of its coordinates and the view.
 * The rest of what an item's draws take from it depends on the block, the states, the materials
 * and their tables: the program, the sides, the states with their texture windows, the colors and
 * the highlight terms, the routines of the six-light program, the second strips and the ranges of
 * the alpha bytes on the card. prepare_item derives that part, and the block keeps it with the
 * bytes of the inputs it read (prepare_inputs). An item of the same block whose inputs are the
 * same bytes takes it again, any other is prepared anew, and draw_item does the rest for every
 * picture. The draws are therefore those of an item prepared every time. */

/* Whether two states hold the same bytes, their padding too, compared as 8-byte words without a call. */
inline bool same_state_bytes(const ZrState &a, const ZrState &b) {
    static_assert(sizeof(ZrState) % 8 == 0, "a state compares as whole 8-byte words");
    const unsigned char *x = reinterpret_cast<const unsigned char *>(&a);
    const unsigned char *y = reinterpret_cast<const unsigned char *>(&b);
    uint64_t differ = 0;
    for (size_t at = 0; at < sizeof(ZrState); at += 8) {
        uint64_t u, v;
        std::memcpy(&u, x + at, 8);
        std::memcpy(&v, y + at, 8);
        differ |= u ^ v;
    }
    return differ == 0;
}

/* What prepare_item derived for a run of the block. The arrays point into the model. */
struct PreparedRun {
    uint32_t material = 0;
    uint32_t n = 0, local = 0;
    bool none = false;      /* the routine NONE of its material: nothing drawn, nothing counted */
    uint8_t untextured = 0; /* windows without an image (ZrSceneStats.untextured_runs) */
    ZrState state = {}, reflection_state = {};
    ZrState second_state = {}; /* the state of its second strip (second_strip_state) */
    bool reflect = false, six_second = false, second_lit = false;
    /* The share of its reflection strip that its surface writes to the reflect output
     * (reflection_share, zr_frame_scene_reflect), 0 for a run without one. */
    uint8_t reflect_share = 0;
    /* The level of detail of its texture where the image has smaller levels (texture_levels). */
    ZrGpuTextureLevels levels = {};
    /* Its image in the item's set, the filter of its material (MMAG) and the alpha reference its
     * levels keep their coverage at, for video.mipmaps and video.anisotropy (levels_for_run). */
    uint32_t image_index = kNone;
    bool linear = false;
    uint8_t alpha_reference = 0;
    ColorProgram program = kProgramLight; /* the run's program on the card */
    const float *positions = nullptr, *tex_t = nullptr, *normals = nullptr, *float_colors = nullptr,
                *face_normals = nullptr;
    const uint8_t *byte_colors = nullptr, *normal_indices = nullptr;
    float map[4] = {}, reflection_map[4] = {}; /* u scale, u offset, v scale, v offset */
    uint32_t reflection_color = 0;
    float multiply_color[4] = {}, material_color[4] = {}, specular[3] = {}, specular_color[3] = {};
    int squarings = 0;
    uint32_t six_program = ZR_MATERIAL_PROGRAM_LIGHT;
    bool fade_specular = false;
    float second_scale[2] = {}, distance_fade[2] = {}, point[3] = {};
    /* The emboss routine (ZR_MATERIAL_PROGRAM_EMBOSS): the vectors of its vertices, or null, and the
     * scale of the light. A third strip is a copy of the run after it, flagged third. */
    const float *emboss_vectors = nullptr;
    float emboss_scale = 0.0f;
    float depth_offset = 0.0f;
    bool keep_beyond = false;
    bool keep_sloped = false;
    bool third = false;
    uint32_t run = 0; /* the index of the run in its block */
    /* The ranges of the alpha bytes of the strip and of its second strip on the card (card_alpha_range),
     * for a frame whose stage is on the card and not the comparison. */
    int range[4] = {0, 255, 0, 255};
};

/* What follows a strip in its item, worked out once with the item's set-up: most strips only lengthen the draw of the
 * strip before them, and walking their set-ups again in every picture was most of the time an item took. */
struct RunStep {
    uint32_t follow = 0;     /* the strips from this one on that have the draw of the strip before it, 0 for none */
    uint32_t vertices = 0;   /* their vertices */
    uint32_t untextured = 0; /* the sum of their untextured */
    uint32_t n = 0, local = 0;
};

/* Whether strip b has the draw of strip a before it and the same record but for its vertices (card_add_run). */
bool run_follows(const PreparedRun &a, const PreparedRun &b, bool two_strips) {
    if (a.none || b.none || a.n < 3 || b.n < 3 || a.material != b.material || a.third != b.third ||
        a.reflect != b.reflect || a.six_second != b.six_second || a.second_lit != b.second_lit ||
        a.keep_beyond != b.keep_beyond || a.keep_sloped != b.keep_sloped ||
        (a.emboss_vectors != nullptr) != (b.emboss_vectors != nullptr) || a.range[0] != b.range[0] ||
        a.range[1] != b.range[1] || !same_state_bytes(a.state, b.state))
        return false;
    if (!two_strips && !a.reflect && !a.six_second)
        return true;
    return a.range[2] == b.range[2] && a.range[3] == b.range[3] && same_state_bytes(a.second_state, b.second_state);
}

/* Texture sets whose uncompressed twin bytes are currently held in RAM and backed by a file system.
 * Released immediately once every image is made, or after an idle window without new image
 * realizations on partially-made sets, so lazy camera pans do not repeatedly re-decompress twins
 * while long-idle sets do not pin tens of megabytes of twin RGBA pixels. */
constexpr uint64_t kResidentSetIdleFrames = 90;
std::mutex resident_sets_mutex;
std::unordered_set<ZrTextureSet *> resident_sets;

uint64_t resident_set_frame(const ZrTextureSet *set) {
    return set && set->context ? zr_context_submitted(set->context) : 0;
}

void note_resident_set(ZrTextureSet *set) {
    if (!set || !set->fs || !set->bytes.data)
        return;
    std::lock_guard<std::mutex> lock(resident_sets_mutex);
    set->last_use_frame = resident_set_frame(set);
    resident_sets.insert(set);
}

void touch_resident_set(ZrTextureSet *set) {
    if (!set || !set->fs || !set->bytes.data)
        return;
    std::lock_guard<std::mutex> lock(resident_sets_mutex);
    set->last_use_frame = resident_set_frame(set);
}

void drop_resident_set(ZrTextureSet *set) {
    if (!set)
        return;
    std::lock_guard<std::mutex> lock(resident_sets_mutex);
    resident_sets.erase(set);
}

/* Releases the bytes of a set opened from the file system once every image is made; give_levels()
 * re-opens the twin on demand if scenery mipmaps are requested later. */
void release_made_set(ZrTextureSet *set) {
    if (!set->fs || !set->bytes.data || set->made < set->images.size())
        return;
    set->bytes.release();
    drop_resident_set(set);
}

/* The image of a set with levels for video.mipmaps "scenery": the levels zr_texture_levels_generate
 * makes, given to the image at its first draw in that mode (an image with stored levels keeps them). */
void give_levels(ZrTextureSet *set, uint32_t index, int alpha_reference) {
    ZrTextureSet::Image &image = set->images[index];
    ZrImage *made = zr_texture_set_image(set, index);
    if (!made || image.levels > 0 || image.generated)
        return;
    image.generated = true;
    /* A replaced image takes levels made from its replacement. */
    if (zr_image_replaced_levels(made, alpha_reference))
        return;
    const int width = static_cast<int>(image.width), height = static_cast<int>(image.height);
    const int levels = zr_texture_levels_count(width, height);
    if (levels < 2)
        return;
    /* The bytes of a set released before video.mipmaps became "scenery" are read again. */
    if (!set->bytes.data) {
        if (!open_twin_by_key(set->fs, set->source_key, set->bytes, "texture set"))
            return;
        note_resident_set(set);
    } else {
        touch_resident_set(set);
    }
    std::vector<uint8_t> pixels(zr_texture_levels_bytes(width, height, levels));
    zr_texture_levels_generate(set->bytes.data + image.offset, width, height, alpha_reference, pixels.data());
    zr_image_update_levels(made, levels, pixels.data());
    release_made_set(set);
}

/* Whether a run is scenery that video.mipmaps "scenery" and video.anisotropy act on: a surface of the
 * map (an item of no object, in the picture as itself or in its depth pass, with its material's own
 * texture), drawn with linear filtering. A material with levels of the game's own (Episode II's ground,
 * roads and walls) is scenery too: it keeps its levels and takes the card's choice of them in place of
 * the original's, which chose by distance alone and drew the far ground as blurred at every resolution.
 * The characters, their equipment, the objects and the projected textures are drawn as the original. */
bool scenery_run(const ZrDrawItem &item, ZrTextureSet *set, const PreparedRun &pr) {
    return item.owner == 0 && (item.role == ZR_ROLE_MAIN || item.role == ZR_ROLE_DEPTH_PREPASS) &&
           !(item.flags & ZR_ITEM_STATE_TEXTURE) && pr.linear && set && pr.image_index < set->images.size();
}

/* Materializes >= 2 uncreated replaced images of a bound texture set in parallel across worker
 * threads, avoiding single-threaded decode/I/O hitches on high-resolution mod packs. */
void prewarm_bound_images(ZrTextureSet *set, const BoundSet *bound) {
    if (!set || !set->context || !bound || !zr_context_images_named(set->context) ||
        set->made >= set->images.size())
        return;
    std::vector<uint32_t> pending;
    for (uint32_t idx : bound->images) {
        if (idx < set->images.size() && !set->images[idx].image)
            pending.push_back(idx);
    }
    if (pending.size() < 2)
        return;
    std::sort(pending.begin(), pending.end());
    pending.erase(std::unique(pending.begin(), pending.end()), pending.end());
    if (pending.size() < 2)
        return;
    if (!set->bytes.data) {
        if (!set->fs || !open_twin_by_key(set->fs, set->source_key, set->bytes, "texture set"))
            return;
        note_resident_set(set);
    } else {
        touch_resident_set(set);
    }
    std::vector<uint32_t> created;
    created.reserve(pending.size());
    for (uint32_t idx : pending) {
        ZrTextureSet::Image &image = set->images[idx];
        image.image = image.levels > 0
                          ? zr_image_create_levels(set->context, static_cast<int>(image.width),
                                                   static_cast<int>(image.height), static_cast<int>(image.levels) + 1)
                          : zr_image_create(set->context, static_cast<int>(image.width), static_cast<int>(image.height));
        if (image.image)
            created.push_back(idx);
    }
    if (created.empty())
        return;
    const size_t hw = std::max<size_t>(std::thread::hardware_concurrency(), 2u);
    const size_t workers = std::min<size_t>(created.size(), std::min<size_t>(hw, 8u));
    std::atomic<size_t> next{0};
    auto run_worker = [&]() {
        for (;;) {
            const size_t pos = next.fetch_add(1, std::memory_order_relaxed);
            if (pos >= created.size())
                break;
            const uint32_t idx = created[pos];
            const ZrTextureSet::Image &image = set->images[idx];
            char window[160];
            std::snprintf(window, sizeof(window), "base 0x%X width %u format 0x%02X x %u y %u palette 0x%X",
                          image.base_block, image.buffer_width, image.pixel_format, image.x, image.y,
                          image.palette_block);
            const ZrTwinImage twin = {set->path.empty() ? nullptr : set->path.c_str(), static_cast<int>(idx), window};
            zr_image_update_twin(image.image, set->bytes.data + image.offset, &twin);
        }
    };
    std::vector<std::thread> threads;
    threads.reserve(workers - 1);
    for (size_t t = 1; t < workers; t++)
        threads.emplace_back(run_worker);
    {
        /* Match the default IEEE-754 float environment of worker threads so parallel decode is deterministic. */
        std::fenv_t saved_env = {};
        std::fegetenv(&saved_env);
        std::fesetenv(FE_DFL_ENV);
        run_worker();
        std::fesetenv(&saved_env);
    }
    for (std::thread &t : threads)
        t.join();
    set->made += created.size();
    release_made_set(set);
}

/* Generates mipmap chains for >= 2 replaced scenery images in parallel under video.mipmaps "scenery". */
void prewarm_scenery_levels(const Scene &scene, const ZrDrawItem &item, ZrTextureSet *set,
                            const std::vector<PreparedRun> &runs) {
    if (scene.mipmaps != ZR_MIPMAPS_SCENERY || item.owner != 0 ||
        (item.role != ZR_ROLE_MAIN && item.role != ZR_ROLE_DEPTH_PREPASS) || (item.flags & ZR_ITEM_STATE_TEXTURE) ||
        !set || !set->context || !zr_context_images_named(set->context))
        return;
    struct PendingMip {
        uint32_t index;
        int alpha_reference;
    };
    std::vector<PendingMip> pending;
    for (const PreparedRun &pr : runs) {
        if (!pr.linear || pr.image_index >= set->images.size())
            continue;
        const ZrTextureSet::Image &img = set->images[pr.image_index];
        if (!img.image || img.levels > 0 || img.generated)
            continue;
        bool seen = false;
        for (const PendingMip &pm : pending) {
            if (pm.index == pr.image_index) {
                seen = true;
                break;
            }
        }
        if (!seen)
            pending.push_back({pr.image_index, pr.alpha_reference});
    }
    if (pending.size() < 2)
        return;
    std::vector<uint8_t> replaced(pending.size(), 0);
    const size_t hw = std::max<size_t>(std::thread::hardware_concurrency(), 2u);
    const size_t workers = std::min<size_t>(pending.size(), std::min<size_t>(hw, 8u));
    std::atomic<size_t> next{0};
    auto run_worker = [&]() {
        for (;;) {
            const size_t pos = next.fetch_add(1, std::memory_order_relaxed);
            if (pos >= pending.size())
                break;
            const PendingMip pm = pending[pos];
            if (zr_image_replaced_levels(set->images[pm.index].image, pm.alpha_reference))
                replaced[pos] = 1;
        }
    };
    std::vector<std::thread> threads;
    threads.reserve(workers - 1);
    for (size_t t = 1; t < workers; t++)
        threads.emplace_back(run_worker);
    {
        /* Match the default IEEE-754 float environment of worker threads so parallel mipgen is deterministic. */
        std::fenv_t saved_env = {};
        std::fegetenv(&saved_env);
        std::fesetenv(FE_DFL_ENV);
        run_worker();
        std::fesetenv(&saved_env);
    }
    for (std::thread &t : threads)
        t.join();
    for (size_t i = 0; i < pending.size(); i++) {
        if (replaced[i])
            set->images[pending[i].index].generated = true;
    }
}

/* The levels of a run's draw (zr_frame_scene_texture_levels): the original's, with the view's factor on
 * q, or for scenery (scenery_run) under video.mipmaps "scenery" or video.anisotropy the card's own, which
 * keeps level 0 as the original samples it wherever the texture is not drawn at less than half its size
 * (ZR_GPU_LEVELS_CARD). A texture with the game's levels uses those; under "scenery" the others get
 * levels made (give_levels, which leaves an image with stored levels as it is). */
ZrGpuTextureLevels levels_for_run(const Scene &scene, const ZrDrawItem &item, ZrTextureSet *set, const PreparedRun &pr) {
    ZrGpuTextureLevels levels = pr.levels;
    const bool scenery = scene.mipmaps == ZR_MIPMAPS_SCENERY;
    if ((scenery || scene.anisotropy > 1) && scenery_run(item, set, pr)) {
        if (scenery)
            give_levels(set, pr.image_index, pr.alpha_reference);
        levels = ZrGpuTextureLevels{};
        levels.mode = ZR_GPU_LEVELS_CARD;
        levels.min_linear = 1;
        levels.anisotropy = static_cast<uint8_t>(scene.anisotropy > 1 ? scene.anisotropy : 0);
        return levels;
    }
    levels.q_scale = scene.view.texture_q_scale > 0.0f ? scene.view.texture_q_scale : 1.0f;
    return levels;
}

/* What prepare_item derived for an item, with the bytes of the inputs it read. */
struct PreparedItem {
    std::vector<uint8_t> inputs;
    uint64_t used = 0; /* the frame (Scene.sequence) that took it last */
    /* The logic frames (Scene.logic) it was prepared in and taken last in, and whether it was taken
     * in a logic frame after the one it was prepared in. */
    uint64_t made_logic = 0, used_logic = 0;
    bool taken = false;
    bool skip = false; /* the item is not drawn */
    /* The stage's input of the item before its picture's values and its runs. */
    StageInput in = {};
    bool skinned = false, mirror = false, blend_colors = false, blend_shape = false, six_split = false,
         raw_point_normals = false, pixel_lit = false, samples_texture = false, any_surface_blend = false;
    int shape_lanes = 4;
    ColorProgram card_program = kProgramLight;
    /* The record's image and texture flag, from the first run. */
    uint32_t record_image = ZR_IMAGE_NONE;
    bool record_textured = false;
    std::vector<PreparedRun> runs;
    std::vector<RunStep> steps; /* one for each of runs */
};

/* The items of a block, the one taken last first. */
struct PreparedBlock {
    std::vector<std::unique_ptr<PreparedItem>> items;
};
const size_t kPreparedPerBlock = 16;

struct PreparedModel {
    std::vector<PreparedBlock> blocks;
    size_t place = 0; /* its index in prepared_models */
};

/* The models with set-ups, for the sweep (sweep_prepared). Of the thread that builds frames, as the
 * models are. */
std::vector<PreparedModel *> prepared_models;
uint64_t prepared_swept = 0; /* the logic frame of the last sweep */
/* The ages are counted in logic frames (zrt_clock_frame_count), so that they last the same at every
 * frame rate. A set-up not taken for kPreparedAge logic frames is freed: an item that comes back
 * after so long is prepared again. The kept ones of a model no longer drawn, of a place or a battle
 * left, would otherwise hold their memory until the model is closed. The sweep runs once every
 * kPreparedSweepEvery logic frames. */
const uint64_t kPreparedAge = 60;
const uint64_t kPreparedSweepEvery = 8;
/* A block with kPreparedFew set-ups or more gives the place of one that was never taken in a logic
 * frame after the one it was prepared in, and was prepared kPreparedUntakenAge logic frames ago or
 * more, to a new one before it takes a new place: the block of an item whose inputs change with
 * every logic frame (a colour or a fade that moves) keeps a few set-ups and not kPreparedPerBlock.
 * Items that come back every few logic frames (an animation of a few steps) are taken again before. */
const size_t kPreparedFew = 4;
const uint64_t kPreparedUntakenAge = 4;

void forget_prepared(PreparedModel *prepared) {
    PreparedModel *last = prepared_models.back();
    prepared_models[prepared->place] = last;
    last->place = prepared->place;
    prepared_models.pop_back();
    delete prepared;
}

/* Frees the set-ups of every model not taken for kPreparedAge logic frames. */
void sweep_prepared(uint64_t logic) {
    if (logic < prepared_swept + kPreparedSweepEvery)
        return;
    prepared_swept = logic;
    for (PreparedModel *model : prepared_models)
        for (PreparedBlock &block : model->blocks) {
            std::vector<std::unique_ptr<PreparedItem>> &items = block.items;
            const size_t before = items.size();
            std::erase_if(items, [&](const std::unique_ptr<PreparedItem> &p) {
                return p->used_logic + kPreparedAge < logic;
            });
            if (items.empty() && before)
                items.shrink_to_fit();
        }
}

/* Appends the bytes of the inputs to a set-up's record of them. */
struct InputWriter {
    std::vector<uint8_t> &out;
    void bytes(const void *p, size_t n) {
        const uint8_t *b = static_cast<const uint8_t *>(p);
        out.insert(out.end(), b, b + n);
    }
    template <typename T> void value(const T &v) {
        bytes(&v, sizeof(T));
    }
    /* A state without the bytes between its fields. */
    void state(const ZrState &s) {
        static_assert(offsetof(ZrState, luma_weights) + sizeof(s.luma_weights) <= offsetof(ZrState, scissor),
                      "the state's byte fields come first");
        bytes(&s, offsetof(ZrState, luma_weights) + sizeof(s.luma_weights));
        bytes(s.scissor, sizeof(s.scissor));
        value(s.texture.kind);
        value(s.texture.slot);
        value(s.texture.image);
    }
};

/* Compares the bytes of the inputs with a set-up's record of them, in the order InputWriter wrote
 * them: same stays true while they are the same. */
struct InputMatch {
    const uint8_t *at, *end;
    bool same = true;
    void bytes(const void *p, size_t n) {
        if (!same)
            return;
        if (static_cast<size_t>(end - at) < n || std::memcmp(at, p, n) != 0) {
            same = false;
            return;
        }
        at += n;
    }
    template <typename T> void value(const T &v) {
        bytes(&v, sizeof(T));
    }
    void state(const ZrState &s) {
        bytes(&s, offsetof(ZrState, luma_weights) + sizeof(s.luma_weights));
        bytes(s.scissor, sizeof(s.scissor));
        value(s.texture.kind);
        value(s.texture.slot);
        value(s.texture.image);
    }
};

/* The material whose texture a run shows: for a material with a texture animation, the frame of the
 * logic frame, one frame per logic frame from the first, so that it plays at the same pace at
 * every frame rate. */
uint32_t shown_material(const ZrModel *model, uint32_t material, uint64_t logic) {
    const Material &m = model->materials[material];
    if (m.frame_count == 0)
        return material;
    return m.frame_first + static_cast<uint32_t>(logic % m.frame_count);
}

/* Gives to w the bytes of everything prepare_item reads of the item and the scene: the fields that
 * tell items apart most often first, and of the tables by material, the entries of the materials
 * of the block's runs. */
template <typename Sink> void prepare_inputs(const Scene &scene, const ZrDrawItem &item, Sink &w) {
    w.value(item.family);
    w.value(item.variant);
    w.value(item.sides);
    w.value(item.flags);
    w.value(item.role);
    const bool light_set = item.light_set >= 1 && item.light_set <= scene.light_sets.size();
    const uint16_t present = (item.texture_set ? 1u : 0u) | (item.bone_matrices && item.bone_count > 0 ? 2u : 0u) |
                             (item.lights ? 4u : 0u) | (light_set ? 8u : 0u) | (item.projection ? 16u : 0u) |
                             (item.highlight ? 32u : 0u) | (item.alpha_fade ? 64u : 0u) |
                             (item.plane_drop ? 128u : 0u) | (item.facing_drop ? 256u : 0u) |
                             (item.material_states ? 512u : 0u) | (item.material_multiply ? 1024u : 0u) |
                             (item.material_programs ? 2048u : 0u) | (item.screen_sample ? 4096u : 0u);
    w.value(present);
    w.state(item.state);
    w.value(scene.lighting);
    w.value(scene.card_mode);
    w.bytes(scene.view.scissor, sizeof(scene.view.scissor));
    w.bytes(item.fog ? item.fog->color : scene.view.fog_color, 3 * sizeof(float));
    if (item.texture_set) {
        w.value(item.texture_set);
        w.value(item.texture_set->serial);
    }
    if (item.lights) {
        w.value(item.lights->program);
        w.value(item.lights->flags);
        w.value(item.lights->point_count);
        w.value(item.lights->ambient[3]);
    }
    w.bytes(item.material_color, sizeof(item.material_color));
    w.value(item.flat_color);
    w.bytes(item.multiply_color, sizeof(item.multiply_color));
    w.value(item.transparency);
    /* The frame each texture animation shows changes the item's textures: the frames, not the logic frame,
     * so that the set-up of a frame is taken again when the animation comes back to it. */
    if (const Block &block = item.model->blocks[item.block]; block.animates)
        for (uint32_t r = 0; r < block.info.run_count; r++)
            w.value(shown_material(item.model, item.model->runs[block.info.first_run + r].material, scene.logic));
    if (item.projection)
        w.value(item.projection->kind);
    if (const ZrHighlightParams *h = item.highlight) {
        w.value(h->scale);
        w.value(h->reflection_alpha);
        const uint8_t states = (h->highlight_state ? 1u : 0u) | (h->reflection_state ? 2u : 0u);
        w.value(states);
        if (h->highlight_state)
            w.state(*h->highlight_state);
        if (h->reflection_state)
            w.state(*h->reflection_state);
    }
    if (!item.material_states && !item.material_multiply && !item.material_programs && !item.material_lights)
        return;
    w.value(item.material_count);
    const Block &block = item.model->blocks[item.block];
    uint32_t last = kNone;
    for (uint32_t r = 0; r < block.info.run_count; r++) {
        const uint32_t m = item.model->runs[block.info.first_run + r].material;
        if (m == last || m >= item.material_count)
            continue;
        last = m;
        if (item.material_states)
            w.state(item.material_states[m]);
        if (item.material_multiply)
            w.bytes(item.material_multiply + m * 4ull, 4 * sizeof(float));
        if (item.material_programs) {
            const ZrMaterialProgram &program = item.material_programs[m];
            w.value(program.program);
            w.bytes(program.specular, sizeof(program.specular));
            w.value(program.fade_specular);
            w.bytes(program.second_scale, sizeof(program.second_scale));
            w.value(program.second_textured);
            w.state(program.second_state);
            w.bytes(program.distance_fade, sizeof(program.distance_fade));
            w.bytes(program.point, sizeof(program.point));
            w.bytes(&program.emboss_scale, sizeof(program.emboss_scale));
            w.state(program.third_state);
            w.value(program.keep_beyond);
        }
        if (item.material_lights) {
            const int program = item.material_lights[m] ? item.material_lights[m]->program : -1;
            w.value(program);
        }
    }
}

/* Blends that draw a surface over the picture rather than adding to, subtracting from, or
 * darkening it: opaque, normal alpha blend, and fixed alpha blend. */
bool surface_blend(uint8_t blend) {
    return blend == ZR_BLEND_NONE || blend == ZR_BLEND_NORMAL || blend == ZR_BLEND_FIXED;
}

/* What every state of the item's runs takes from the item and the view. */
void finish_state(ZrState &s, const float *fog_color, const ZrViewParams &view, bool untextured, uint16_t flags) {
    if (s.fog)
        for (int k = 0; k < 3; k++)
            s.fog_color[k] = clamp_byte(fog_color[k]);
    if (!s.scissor_enable && view.scissor[2] > 0) {
        s.scissor_enable = 1;
        std::memcpy(s.scissor, view.scissor, sizeof(s.scissor));
    }
    if (untextured && !(flags & ZR_ITEM_STATE_TEXTURE))
        s.texture = ZrTextureRef{};
}

/* The records of the strips that have the draw of the strip before them (RunStep.follow of the first, s), as card_add_run
 * makes them one by one: the last record is that strip's. False, with nothing changed, when the limit of the vertices or
 * the end of that draw stands in the way. */
bool card_add_followers(ZrFrame *f, zr_vstage::Frame &cf, const RunStep *s, bool second, uint64_t limit, uint32_t family,
                        uint32_t variant) {
    using namespace zr_vstage;
    const uint32_t k = s->follow, total = s->vertices, end = cf.vertices + total;
    if (static_cast<uint64_t>(end) + (second ? end : cf.seconds) > limit || cf.runs.size() < kRunWords)
        return false;
    const size_t at = cf.runs.size();
    const uint32_t r0 = static_cast<uint32_t>(at / kRunWords);
    if (!zr_frame_card_continue(f, (cf.vertices - 2 * r0) * 3, (total - 2 * k) * 3))
        return false;
    cf.runs.resize(at + static_cast<size_t>(k) * kRunWords);
    uint32_t *w = &cf.runs[at];
    const uint32_t *head = w - kRunWords;
    uint32_t first = cf.vertices;
    for (uint32_t i = 0; i < k; i++, w += kRunWords) {
        w[kRunItem] = head[kRunItem];
        w[kRunCount] = s[i].n;
        w[kRunFirst] = first;
        w[kRunBlock] = head[kRunBlock];
        w[kRunLocal] = s[i].local;
        w[kRunMaterial] = head[kRunMaterial];
        w[kRunModes] = head[kRunModes];
        w[kRunSecond] = second ? first : zr_vstage::kNone;
        first += s[i].n;
        while (cf.groups.size() * kGroupSize < first)
            cf.groups.push_back(r0 + i);
    }
    cf.vertices = end;
    cf.triangles += total - 2 * k;
    if (second)
        cf.seconds = std::max(cf.seconds, end);
    cf.run_family.insert(cf.run_family.end(), k, static_cast<uint8_t>(family));
    cf.run_variant.insert(cf.run_variant.end(), k, static_cast<uint8_t>(variant));
    return true;
}

/* Derives the set-up of an item (see above) from the inputs prepare_inputs reads. */
void prepare_item(const Scene &scene, const ZrDrawItem &item, PreparedItem &p) {
    ZrModel *model = item.model;
    const Block &block = model->blocks[item.block];
    const uint32_t family = item.family;
    p.skip = false;
    p.runs.clear();
    p.steps.clear();
    p.record_image = ZR_IMAGE_NONE;
    p.record_textured = false;
    const bool silhouette = family == ZR_FAMILY_TEX_ENV, drop = family == ZR_FAMILY_DROP;
    const bool proreal = family == ZR_FAMILY_PROREAL;
    if (family != ZR_FAMILY_PLAIN && family != ZR_FAMILY_ENV && family != ZR_FAMILY_ADD &&
        family != ZR_FAMILY_ADD_ENV && !silhouette && !drop && !proreal) {
        if (first_report(kReportFamily, family))
            zlog_write(log_channel(), ZLOG_WARN, "the %s family is unknown, its items are not drawn",
                       family_name(family));
        p.skip = true;
        return;
    }
    if (proreal && !item.projection) {
        if (first_report(kReportFamily, family))
            zlog_write(log_channel(), ZLOG_WARN, "an item of the %s family came without its projection: not drawn",
                       family_name(family));
        p.skip = true;
        return;
    }
    /* The silhouette and drop shadow families have no program for the map vertex layout. */
    if ((silhouette || drop) && map_layout_block(*model, block)) {
        p.skip = true;
        return;
    }
    if (item.projection && !proreal && first_report(kReportProjection, family))
        zlog_write(log_channel(), ZLOG_WARN, "a projection on an item of the %s family is not used",
                   family_name(family));
    const uint32_t arrays = block.info.arrays;
    const bool skin_family = family == ZR_FAMILY_ENV || family == ZR_FAMILY_ADD_ENV || silhouette || drop || proreal;
    bool skinned = skin_family && (arrays & ZR_ARRAY_SKIN) && block.info.joint_mode != 0;
    if (skinned && (!item.bone_matrices || item.bone_count <= 0)) {
        if (first_report(kReportNoBones, family))
            zlog_write(log_channel(), ZLOG_WARN,
                       "a skinned block of the %s family ('%s' of '%s') came without bone matrices: such blocks "
                       "are drawn with the part matrix alone",
                       family_name(family), block.info.name, model->info.name);
        skinned = false;
    }
    p.skinned = skinned;
    const bool point_family = family == ZR_FAMILY_ADD || family == ZR_FAMILY_ADD_ENV;
    uint32_t variant = item.variant;
    if (silhouette)
        variant = ZR_VARIANT_LIGHT;
    /* The projected texture programs have no highlight. */
    if (proreal && variant != ZR_VARIANT_VERTEX_COLOR)
        variant = ZR_VARIANT_LIGHT;
    if (variant > ZR_VARIANT_REFLECTION)
        variant = ZR_VARIANT_LIGHT;
    if (variant >= ZR_VARIANT_SPECULAR && !(arrays & ZR_ARRAY_NORMALS)) {
        if (first_report(kReportNoNormals, family))
            zlog_write(log_channel(), ZLOG_WARN,
                       "a highlight program of the %s family on a block without normals ('%s' of '%s'): it is "
                       "drawn lit without",
                       family_name(family), block.info.name, model->info.name);
        variant = ZR_VARIANT_LIGHT;
    }
    /* The face test exists in the four families that draw the picture. */
    uint32_t sides = (silhouette || drop || proreal) ? static_cast<uint32_t>(ZR_SIDES_BOTH) : item.sides;
    if (sides > ZR_SIDES_BACK)
        sides = ZR_SIDES_BOTH;
    const bool face_skinned = family == ZR_FAMILY_ENV || family == ZR_FAMILY_ADD_ENV;
    /* The shape blend runs when the strips ask for it. The target kind selects colors, with
     * one pair per vertex, or positions and normals, with two. */
    bool blend_colors = false, blend_shape = false;
    if ((arrays & ZR_ARRAY_MORPH) && (block.layout & kLayoutShapeBlend)) {
        blend_colors = block.shape_bytes[3] == kShapeColors;
        blend_shape = !blend_colors;
        if (block.morph_quadwords != (blend_colors ? 2u : 4u)) {
            if (first_report(kReportShapeLayout, family))
                zlog_write(log_channel(), ZLOG_WARN,
                           "the shape targets of '%s' of '%s' do not have the size of their kind: the block is "
                           "drawn without the blend",
                           block.info.name, model->info.name);
            blend_colors = blend_shape = false;
        }
    }
    p.blend_colors = blend_colors;
    p.blend_shape = blend_shape;
    p.shape_lanes =
        variant == ZR_VARIANT_VERTEX_COLOR && (family == ZR_FAMILY_PLAIN || family == ZR_FAMILY_ADD) ? 3 : 4;

    StageInput &in = p.in;
    in = StageInput{};
    std::memcpy(in.multiply_color, item.multiply_color, sizeof(in.multiply_color));
    in.byte_colors_signed = (arrays & ZR_ARRAY_BYTE_COLORS_SIGNED) != 0;
    in.no_clip_test = silhouette;
    in.variant = variant;
    in.family = family;
    /* The second light program has its point lights in every family. six_split: an item lit from
     * its own lights, by the second or the third program (own_lights). */
    const bool six_split = own_lights(item.lights);
    p.six_split = six_split;
    in.point_lights =
        point_family || (item.lights && item.lights->program == ZR_LIGHT_PROGRAM_SIX_SPLIT && item.lights->point_count > 0);
    in.alpha_limit = silhouette ? 110.0f : 128.0f;
    in.skinned = face_skinned;
    in.sides = sides;
    /* The highlight programs and the skinned programs bring the normal to length 1 when the
     * block asks for it, except the front face programs of the rigid ADD family. */
    const bool add_front = family == ZR_FAMILY_ADD && sides == ZR_SIDES_FRONT;
    in.normalize = (item.flags & ZR_ITEM_NORMALIZE) && (skinned || (variant >= ZR_VARIANT_SPECULAR && !add_front));
    /* The rigid ADD highlight programs compute the point lights before that. */
    p.raw_point_normals = in.normalize && family == ZR_FAMILY_ADD;
    if (drop) {
        /* One flat color: lane w of the ambient color in all four lanes. */
        uint32_t lane = color_byte(item.lights ? item.lights->ambient[3] : 128.0f, 255.0f);
        in.flat = true;
        in.flat_color = lane | lane << 8 | lane << 16 | lane << 24;
    } else if (silhouette && block.info.joint_mode == 4) {
        /* The silhouette program for up to four joints writes the alpha alone (110). Its red,
         * green and blue are what the color register kept from the work before it, the last
         * color of another program of the family or the multiply color of a material batch.
         * Such leftovers of the unit are not kept here: they are written as 0. */
        in.flat = true;
        in.flat_color = 110u << 24;
    } else if (item.flags & ZR_ITEM_FLAT_COLOR) {
        in.flat = true;
        in.flat_color = item.flat_color;
    }
    p.mirror = (item.flags & ZR_ITEM_MIRROR_Y) && skinned && face_skinned;
    /* Per-pixel lighting takes over the light of the lit programs of the four families that draw
     * the picture, for a block with normals and an item whose lights are a set of the scene. The
     * others keep the vertex stage's: the vertex color programs (the map's light is in its colors),
     * blocks without normals or with normals from the table, the projected texture (a projector's
     * light), the silhouette, the drop shadow, flat colors, signed byte colors, and the lights that
     * are no set of the scene. */
    const bool light_set = item.light_set >= 1 && item.light_set <= scene.light_sets.size();
    p.pixel_lit = scene.lighting == ZR_LIGHTING_PIXEL && (light_set || six_split) && item.lights &&
                  (family == ZR_FAMILY_PLAIN || family == ZR_FAMILY_ENV || family == ZR_FAMILY_ADD ||
                   family == ZR_FAMILY_ADD_ENV) &&
                  variant != ZR_VARIANT_VERTEX_COLOR && (arrays & ZR_ARRAY_NORMALS) && !in.flat &&
                  !(arrays & ZR_ARRAY_BYTE_COLORS_SIGNED);
    in.pixel_light = p.pixel_lit;
    const float *fog_color = item.fog ? item.fog->color : scene.view.fog_color;
    /* The projector's matrix takes the place of the fog parameters in the PROREAL family. The
     * vertices carry fog values when the item's state has fog on; a material state turns it off
     * for its runs. */
    in.fog_off = !item.state.fog || (item.flags & ZR_ITEM_NO_FOG_VALUE) || proreal;
    in.fog_constant = family == ZR_FAMILY_ENV || family == ZR_FAMILY_ADD_ENV;
    if (proreal)
        in.hard_step = item.projection->kind == ZR_PROJECTION_HARD_STEP;
    /* The silhouette and the drop shadow are drawn without a texture: the model library
     * clears the texture bit of the block's GIF tag in the texture pass, and draws the drop
     * pass with its standard tag with texturing off. */
    const bool untextured = silhouette || drop;
    ZrState state = item.state;
    finish_state(state, fog_color, scene.view, untextured, item.flags);

    const ZrHighlightParams *extra = item.highlight;
    const float highlight_scale = extra ? extra->scale : 1.0f;

    /* The images of the set are looked up only when a strip of the block samples them: the
     * texture of a textured pass, or the reflection. The drop shadow and the silhouette draw
     * without a texture (their GIF tags turn it off) and the projected texture pass samples
     * its own image, so the set they carry, whichever was current, is never read. */
    const bool samples_texture = !(item.flags & ZR_ITEM_STATE_TEXTURE) && !untextured && !proreal;
    p.samples_texture = samples_texture;
    const BoundSet *bound = item.texture_set && (samples_texture || variant == ZR_VARIANT_REFLECTION)
                                ? bound_set(model, item.texture_set)
                                : nullptr;
    if (bound)
        prewarm_bound_images(item.texture_set, bound);
    p.card_program = card_program(variant, (arrays & ZR_ARRAY_NORMALS) != 0);
    /* The ranges of the alpha bytes are those of a frame whose stage is on the card. */
    const bool ranges = scene.card_mode != ZR_VERTEX_STAGE_PRECISE && scene.card_mode != ZR_VERTEX_STAGE_COMPARE;
    const int margin = scene.card_mode == ZR_VERTEX_STAGE_VERY_FAST ? 1 : 0;

    p.runs.resize(block.info.run_count);
    std::vector<PreparedRun> thirds;
    for (uint32_t r = 0; r < block.info.run_count; r++) {
        PreparedRun &pr = p.runs[r];
        pr = PreparedRun{};
        const Run &run = model->runs[block.info.first_run + r];
        const Material &material = model->materials[run.material];
        const uint32_t n = run.vertex_count;
        pr.material = run.material;
        pr.run = r;
        pr.n = n;
        pr.local = run.first_vertex - block.first_vertex;
        if (item.material_states && run.material < item.material_count) {
            state = item.material_states[run.material];
            finish_state(state, fog_color, scene.view, untextured, item.flags);
        }
        /* The routine of the run's material in the six-light program, or in the vertex colour
         * program, which has the environment routine and the point highlight. */
        const bool vertex_color_routines = variant == ZR_VARIANT_VERTEX_COLOR;
        const ZrMaterialProgram *six = ((six_split && variant == ZR_VARIANT_LIGHT) || vertex_color_routines) &&
                                               (arrays & ZR_ARRAY_NORMALS) && item.material_programs &&
                                               run.material < item.material_count
                                           ? &item.material_programs[run.material]
                                           : nullptr;
        if (six && six->program == ZR_MATERIAL_PROGRAM_NONE) {
            pr.none = true;
            continue;
        }
        in.six_program = six ? six->program : ZR_MATERIAL_PROGRAM_LIGHT;
        /* The map program of Episodes II and III: a material with bit 0x1 of its vertex-format word
         * adds 4.0 to the screen depth's offset (its part style's value), which moves its vertices
         * 64 units of the console's 24-bit depth (16 of this one, which leaves out the console's
         * four fraction bits) toward the camera. x, y and the clip test stay. */
        in.depth_offset = variant == ZR_VARIANT_VERTEX_COLOR && (material.vertex_format & 1u) ? kMapDepthOffset : 0.0f;
        if (vertex_color_routines ? in.six_program != ZR_MATERIAL_PROGRAM_ENVIRONMENT &&
                                        in.six_program != ZR_MATERIAL_PROGRAM_POINT_HIGHLIGHT &&
                                        in.six_program != ZR_MATERIAL_PROGRAM_EMBOSS
                                  : in.six_program > ZR_MATERIAL_PROGRAM_ENVIRONMENT &&
                                        in.six_program != ZR_MATERIAL_PROGRAM_EMBOSS)
            in.six_program = ZR_MATERIAL_PROGRAM_LIGHT;
        /* The emboss routine needs the vectors of a twin of version 7. */
        const bool emboss = in.six_program == ZR_MATERIAL_PROGRAM_EMBOSS;
        if (emboss && model->section_count[kSecEmbossVectors] == 0)
            in.six_program = ZR_MATERIAL_PROGRAM_LIGHT;
        in.emboss_vectors = in.six_program == ZR_MATERIAL_PROGRAM_EMBOSS
                                ? reinterpret_cast<const float *>(model->section[kSecEmbossVectors]) +
                                      run.first_vertex * 9ull
                                : nullptr;
        in.emboss_scale = in.emboss_vectors ? six->emboss_scale : 0.0f;
        for (int k = 0; k < 3; k++)
            in.point[k] = in.six_program == ZR_MATERIAL_PROGRAM_POINT_HIGHLIGHT ? six->point[k] : 0.0f;
        in.fade_specular = six && six->fade_specular;
        /* The distance fade of the run's material, which only the vertex colour program has. */
        const ZrMaterialProgram *routine =
            item.material_programs && run.material < item.material_count ? &item.material_programs[run.material]
                                                                          : nullptr;
        in.distance_fade[0] = vertex_color_routines && routine ? routine->distance_fade[0] : 0.0f;
        in.distance_fade[1] = vertex_color_routines && routine ? routine->distance_fade[1] : 0.0f;
        pr.keep_beyond = routine && routine->keep_beyond != 0;
        pr.keep_sloped = (item.flags & ZR_ITEM_KEEP_SLOPED) != 0;
        for (int k = 0; k < 2; k++)
            in.second_scale[k] = six ? six->second_scale[k] : 1.0f;
        if (n < 3)
            continue;

        /* The texture of the run. */
        in.u_scale = in.v_scale = 1.0f;
        in.u_offset = in.v_offset = 0.0f;
        if (samples_texture) {
            const uint32_t shown = shown_material(model, run.material, scene.logic);
            const Window &w = model->materials[shown].texture;
            ZrImage *image = nullptr;
            uint32_t index = kNone;
            if (w.mode != 0 && bound) {
                index = bound->images[shown * 2ull];
                if (index != kNone)
                    image = zr_texture_set_image(item.texture_set, index);
            }
            if (image) {
                float map[4];
                window_state(w, image, state, map);
                pr.levels = texture_levels(w, item.texture_set->images[index].levels);
                pr.image_index = index;
                pr.linear = state.filter_linear != 0;
                pr.alpha_reference = state.alpha_test == ZR_ATEST_GEQUAL || state.alpha_test == ZR_ATEST_GREATER
                                         ? state.alpha_ref
                                         : 64;
                in.u_scale = map[0];
                in.u_offset = map[1];
                in.v_scale = map[2];
                in.v_offset = map[3];
                if (r == 0) {
                    p.record_image = index;
                    p.record_textured = true;
                }
            } else {
                state.texture = ZrTextureRef{};
                if (w.mode != 0)
                    pr.untextured++;
            }
        }

        /* The multiply color of the run, and its material color times that. Lane w is the alpha. */
        const float *multiply = item.material_multiply && run.material < item.material_count
                                    ? item.material_multiply + run.material * 4ull
                                    : item.multiply_color;
        std::memcpy(in.multiply_color, multiply, sizeof(in.multiply_color));
        const float *color = (item.flags & ZR_ITEM_MATERIAL_COLOR) ? item.material_color : material.color;
        for (int k = 0; k < 3; k++)
            in.material_color[k] = color[k] * multiply[k];
        in.material_color[3] = material.alpha_scale * item.transparency * multiply[3];
        for (int k = 0; k < 3; k++) {
            in.specular_color[k] = material.specular[k];
            in.specular[k] = material.specular[k] * highlight_scale;
        }
        /* The highlight is squared k + 1 times, with k the exponent of the material. */
        float exponent = material.specular_exponent;
        in.squarings = !(exponent > 0.0f) ? 1 : exponent > 15.0f ? 16 : static_cast<int>(exponent) + 1;
        /* A routine of the six-light program takes its own specular factor. */
        if (in.six_program != ZR_MATERIAL_PROGRAM_LIGHT)
            for (int k = 0; k < 3; k++)
                in.specular[k] = six->specular[k];

        in.positions = reinterpret_cast<const float *>(model->section[kSecPositions]) + run.first_vertex * 4ull;
        in.tex_t = reinterpret_cast<const float *>(model->section[kSecTexT]) + run.first_vertex;
        in.normals = (arrays & ZR_ARRAY_NORMALS) ? reinterpret_cast<const float *>(model->section[kSecNormals]) +
                                                       (block.first[0] + pr.local) * 3ull
                                                 : nullptr;
        in.float_colors = (arrays & ZR_ARRAY_FLOAT_COLORS) ? reinterpret_cast<const float *>(
                                                                  model->section[kSecFloatColors]) +
                                                                  (block.first[1] + pr.local) * 4ull
                                                            : nullptr;
        in.byte_colors = (arrays & ZR_ARRAY_BYTE_COLORS)
                             ? model->section[kSecByteColors] + (block.first[2] + pr.local) * 4ull
                             : nullptr;
        in.normal_indices = (arrays & ZR_ARRAY_NORMAL_INDICES)
                                ? model->section[kSecNormalIndices] + (block.first[3] + pr.local)
                                : nullptr;
        in.face_normals = (arrays & ZR_ARRAY_FACE_NORMALS) ? reinterpret_cast<const float *>(
                                                                  model->section[kSecFaceNormals]) +
                                                                  (block.first[4] + pr.local) * 3ull
                                                            : nullptr;

        /* The reflection strip of the run, when its window has an image. */
        ZrState reflection_state = {};
        bool reflect = false;
        if (variant == ZR_VARIANT_REFLECTION && bound && material.reflection.mode != 0) {
            uint32_t index = bound->images[run.material * 2ull + 1];
            ZrImage *image = index != kNone ? zr_texture_set_image(item.texture_set, index) : nullptr;
            if (image) {
                if (extra && extra->reflection_state) {
                    reflection_state = *extra->reflection_state;
                } else {
                    reflection_state = state;
                    reflection_state.blend = ZR_BLEND_NORMAL;
                    reflection_state.depth_write = 0;
                }
                float map[4];
                window_state(material.reflection, image, reflection_state, map);
                in.reflection_u_scale = map[0];
                in.reflection_u_offset = map[1];
                in.reflection_v_scale = map[2];
                in.reflection_v_offset = map[3];
                /* The model library writes the alpha times 128 as a whole number, and the
                 * rasteriser takes its low 8 bits. */
                float alpha = extra ? extra->reflection_alpha : material.specular[3];
                float scaled = alpha * 128.0f;
                if (!(scaled > -2147483520.0f))
                    scaled = -2147483520.0f;
                if (scaled > 2147483520.0f)
                    scaled = 2147483520.0f;
                uint32_t lane = static_cast<uint32_t>(static_cast<int32_t>(scaled)) & 0xFFu;
                in.reflection_color = lane | lane << 8 | lane << 16 | lane << 24;
                reflect = true;
            } else {
                pr.untextured++;
            }
        }
        /* The second strip of a routine of the six-light program: its own state, and the image of the
         * material's second register set when it samples one. */
        const bool six_second = in.six_program == ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP ||
                                in.six_program == ZR_MATERIAL_PROGRAM_ENVIRONMENT || in.emboss_vectors;
        if (six_second) {
            reflection_state = six->second_state;
            finish_state(reflection_state, fog_color, scene.view, untextured, item.flags);
            reflection_state.texture = ZrTextureRef{};
            in.reflection_u_scale = in.reflection_v_scale = 1.0f;
            in.reflection_u_offset = in.reflection_v_offset = 0.0f;
            if (six->second_textured && material.reflection.mode != 0) {
                const uint32_t index = bound ? bound->images[run.material * 2ull + 1] : kNone;
                ZrImage *image = index != kNone ? zr_texture_set_image(item.texture_set, index) : nullptr;
                if (image) {
                    float map[4];
                    window_state(material.reflection, image, reflection_state, map);
                    in.reflection_u_scale = map[0];
                    in.reflection_u_offset = map[1];
                    in.reflection_v_scale = map[2];
                    in.reflection_v_offset = map[3];
                } else {
                    pr.untextured++;
                }
            }
        }
        /* A second strip lit per pixel: the highlight strips, except one whose highlight takes the
         * vertex's fade factor, which the pixel's light has not. */
        pr.second_lit = !reflect && in.six_program != ZR_MATERIAL_PROGRAM_ENVIRONMENT && !in.emboss_vectors &&
                        !(in.fade_specular && item.alpha_fade);
        pr.program = (six_split || vertex_color_routines) && (arrays & ZR_ARRAY_NORMALS)
                         ? six_color_program(in.six_program, p.card_program)
                         : p.card_program;
        /* The run's lights (as the draw takes them by material_lights): the field program draws
         * the routines of the variant as its LIGHT routine. */
        const ZrLightParams *run_lights =
            six_split && item.material_lights && run.material < item.material_count && item.material_lights[run.material]
                ? item.material_lights[run.material]
                : item.lights;
        if (variant != ZR_VARIANT_VERTEX_COLOR && run_lights && run_lights->program == ZR_LIGHT_PROGRAM_FIELD &&
            pr.program != kProgramSixHighlight && pr.program != kProgramSixStrip &&
            pr.program != kProgramSixEnvironment && pr.program != kProgramEmboss)
            pr.program = kProgramLight;
        pr.reflect = reflect;
        pr.six_second = six_second;
        pr.state = state;
        pr.reflection_state = reflection_state;
        if (variant == ZR_VARIANT_SPECULAR_TWO_STRIPS || reflect || six_second)
            pr.second_state = second_strip_state(reflect || six_second, state, reflection_state, extra);
        if (!(item.flags & ZR_ITEM_NO_SSR) && (reflect || (six_second && in.six_program == ZR_MATERIAL_PROGRAM_ENVIRONMENT)))
            pr.reflect_share =
                static_cast<uint8_t>(reflection_share(pr.second_state, reflect ? in.reflection_color : 0));
        if (ranges) {
            /* The range of the alpha bytes of each strip. The card's own floats get a margin of one
             * step for the rounding of a product. The alpha fade is the item's, the arrays the
             * model's. */
            const bool second_strip = variant == ZR_VARIANT_SPECULAR_TWO_STRIPS || reflect || six_second;
            in.alpha_fade = item.alpha_fade;
            const ZrLightParams *lights_before = in.lights;
            in.lights = run_lights;
            const uint32_t run_index = block.info.first_run + r;
            card_alpha_range(model, run_index, in, n, pr.program, blend_colors, false, false, margin, &pr.range[0],
                             &pr.range[1]);
            if (second_strip)
                card_alpha_range(model, run_index, in, n, pr.program, blend_colors, true, reflect, margin,
                                 &pr.range[2], &pr.range[3]);
            in.alpha_fade = nullptr;
            in.lights = lights_before;
        }
        pr.positions = in.positions;
        pr.tex_t = in.tex_t;
        pr.normals = in.normals;
        pr.float_colors = in.float_colors;
        pr.byte_colors = in.byte_colors;
        pr.normal_indices = in.normal_indices;
        pr.face_normals = in.face_normals;
        pr.map[0] = in.u_scale;
        pr.map[1] = in.u_offset;
        pr.map[2] = in.v_scale;
        pr.map[3] = in.v_offset;
        pr.reflection_map[0] = in.reflection_u_scale;
        pr.reflection_map[1] = in.reflection_u_offset;
        pr.reflection_map[2] = in.reflection_v_scale;
        pr.reflection_map[3] = in.reflection_v_offset;
        pr.reflection_color = in.reflection_color;
        std::memcpy(pr.multiply_color, in.multiply_color, sizeof(pr.multiply_color));
        std::memcpy(pr.material_color, in.material_color, sizeof(pr.material_color));
        std::memcpy(pr.specular, in.specular, sizeof(pr.specular));
        std::memcpy(pr.specular_color, in.specular_color, sizeof(pr.specular_color));
        pr.squarings = in.squarings;
        pr.six_program = in.six_program;
        pr.fade_specular = in.fade_specular;
        std::memcpy(pr.second_scale, in.second_scale, sizeof(pr.second_scale));
        std::memcpy(pr.distance_fade, in.distance_fade, sizeof(pr.distance_fade));
        std::memcpy(pr.point, in.point, sizeof(pr.point));
        pr.emboss_vectors = in.emboss_vectors;
        pr.emboss_scale = in.emboss_scale;
        pr.depth_offset = in.depth_offset;
        if (in.emboss_vectors) {
            /* The third strip of the emboss routine: the first strip's colors over the image of the
             * material's second register set at the first layer's coordinates, with its own state. */
            PreparedRun third = pr;
            third.third = true;
            third.six_second = false;
            third.untextured = 0;
            third.reflect_share = 0;
            third.state = six->third_state;
            finish_state(third.state, fog_color, scene.view, untextured, item.flags);
            third.state.texture = ZrTextureRef{};
            third.map[0] = third.map[2] = 1.0f;
            third.map[1] = third.map[3] = 0.0f;
            third.levels = ZrGpuTextureLevels{};
            third.image_index = kNone;
            if (six->second_textured && material.reflection.mode != 0) {
                const uint32_t index = bound ? bound->images[run.material * 2ull + 1] : kNone;
                ZrImage *image = index != kNone ? zr_texture_set_image(item.texture_set, index) : nullptr;
                if (image) {
                    window_state(material.reflection, image, third.state, third.map);
                    third.levels = texture_levels(material.reflection, item.texture_set->images[index].levels);
                    third.image_index = index;
                    third.linear = third.state.filter_linear != 0;
                }
            }
            thirds.push_back(third);
        }
    }
    /* The third strips of the emboss routine follow their runs. */
    if (!thirds.empty()) {
        std::vector<PreparedRun> runs;
        runs.reserve(p.runs.size() + thirds.size());
        size_t next = 0;
        for (const PreparedRun &run : p.runs) {
            runs.push_back(run);
            if (next < thirds.size() && thirds[next].run == run.run && run.emboss_vectors)
                runs.push_back(thirds[next++]);
        }
        p.runs = std::move(runs);
    }
    const bool two_strips = in.variant == ZR_VARIANT_SPECULAR_TWO_STRIPS;
    p.steps.assign(p.runs.size(), RunStep{});
    for (size_t r = p.runs.size(); r-- > 0;) {
        RunStep &step = p.steps[r];
        const PreparedRun &run = p.runs[r];
        step.n = run.n;
        step.local = run.local;
        if (r == 0 || !run_follows(p.runs[r - 1], run, two_strips))
            continue;
        const RunStep next = r + 1 < p.runs.size() ? p.steps[r + 1] : RunStep{};
        step.follow = 1 + next.follow;
        step.vertices = run.n + next.vertices;
        step.untextured = run.untextured + next.untextured;
    }
    /* The runs take their own values: the item's input keeps those of no run. */
    std::memcpy(in.multiply_color, item.multiply_color, sizeof(in.multiply_color));
    /* Items whose active runs all add to, subtract from, or darken the picture (e.g. additive rain,
     * fog, and glow models whose per-material blend lives in material_states) neither receive
     * dynamic shadows nor need per-pixel lighting: let the vertex stage light them. */
    bool any_surface = false;
    for (const PreparedRun &run : p.runs) {
        if (!run.none && run.n >= 3 && surface_blend(run.state.blend)) {
            any_surface = true;
            break;
        }
    }
    p.any_surface_blend = any_surface;
    if (!any_surface) {
        p.pixel_lit = false;
        in.pixel_light = false;
    }
}

/* The check of the kept set-ups (ZOHAR_SCENE_PREPARE_CHECK=1): every item taken from the block's
 * kept ones is prepared again and the two compared; the totals are written when the program ends. */
std::atomic<int> prepare_check_state{-1}; /* -1 not read from the environment yet */
std::atomic<uint64_t> prepare_check_items{0}, prepare_check_differ{0};

void prepare_check_report() {
    std::fprintf(stderr, "scene prepare check: %llu kept set-ups taken, %llu of them differ from one made again\n",
                 static_cast<unsigned long long>(prepare_check_items.load()),
                 static_cast<unsigned long long>(prepare_check_differ.load()));
}

bool prepare_check_on() {
    int state = prepare_check_state.load(std::memory_order_relaxed);
    if (state < 0) {
        const char *value = std::getenv("ZOHAR_SCENE_PREPARE_CHECK");
        state = value && value[0] == '1' ? 1 : 0;
        prepare_check_state.store(state, std::memory_order_relaxed);
        if (state == 1)
            std::atexit(prepare_check_report);
    }
    return state == 1;
}

/* Whether two states are the same but for the bytes between their fields. */
bool same_state(const ZrState &a, const ZrState &b) {
    std::vector<uint8_t> x, y;
    InputWriter wa{x}, wb{y};
    wa.state(a);
    wb.state(b);
    return x == y;
}

bool same_run(const PreparedRun &a, const PreparedRun &b) {
    if (!same_state(a.state, b.state) || !same_state(a.reflection_state, b.reflection_state) ||
        !same_state(a.second_state, b.second_state))
        return false;
    PreparedRun x = a, y = b;
    std::memset(static_cast<void *>(&x.state), 0, sizeof(x.state));
    std::memset(static_cast<void *>(&y.state), 0, sizeof(y.state));
    std::memset(static_cast<void *>(&x.reflection_state), 0, sizeof(x.reflection_state));
    std::memset(static_cast<void *>(&y.reflection_state), 0, sizeof(y.reflection_state));
    std::memset(static_cast<void *>(&x.second_state), 0, sizeof(x.second_state));
    std::memset(static_cast<void *>(&y.second_state), 0, sizeof(y.second_state));
    return std::memcmp(static_cast<const void *>(&x), static_cast<const void *>(&y), sizeof(x)) == 0;
}

void prepare_check(const Scene &scene, const ZrDrawItem &item, const PreparedItem &kept) {
    PreparedItem again;
    prepare_item(scene, item, again);
    bool same = again.skip == kept.skip && again.runs.size() == kept.runs.size() &&
                std::memcmp(static_cast<const void *>(&again.in), static_cast<const void *>(&kept.in),
                            sizeof(again.in)) == 0 &&
                again.skinned == kept.skinned && again.mirror == kept.mirror &&
                again.blend_colors == kept.blend_colors && again.blend_shape == kept.blend_shape &&
                again.six_split == kept.six_split && again.raw_point_normals == kept.raw_point_normals &&
                again.pixel_lit == kept.pixel_lit && again.samples_texture == kept.samples_texture &&
                again.any_surface_blend == kept.any_surface_blend &&
                again.shape_lanes == kept.shape_lanes && again.card_program == kept.card_program &&
                again.record_image == kept.record_image && again.record_textured == kept.record_textured;
    for (size_t r = 0; same && r < again.runs.size(); r++)
        same = same_run(again.runs[r], kept.runs[r]);
    prepare_check_items.fetch_add(1, std::memory_order_relaxed);
    if (!same && prepare_check_differ.fetch_add(1, std::memory_order_relaxed) == 0)
        zlog_write(log_channel(), ZLOG_ERROR, "the kept set-up of '%s' of '%s' differs from one made again",
                   item.model->blocks[item.block].info.name, item.model->info.name);
}

/* The set-up of an item: the block's kept one when its inputs are the same bytes, else one prepared
 * now in the place of one never taken again (kPreparedFew), or of the one taken longest ago when the
 * block holds kPreparedPerBlock. */
const PreparedItem &prepared_item(Scene &scene, const ZrDrawItem &item) {
    ZrModel *model = item.model;
    sweep_prepared(scene.logic);
    if (!model->prepared) {
        model->prepared = new PreparedModel();
        model->prepared->place = prepared_models.size();
        prepared_models.push_back(model->prepared);
    }
    std::vector<PreparedBlock> &blocks = model->prepared->blocks;
    if (blocks.size() != model->blocks.size())
        blocks.resize(model->blocks.size());
    std::vector<std::unique_ptr<PreparedItem>> &items = blocks[item.block].items;
    for (size_t k = 0; k < items.size(); k++) {
        PreparedItem &p = *items[k];
        InputMatch match{p.inputs.data(), p.inputs.data() + p.inputs.size()};
        prepare_inputs(scene, item, match);
        if (!match.same || match.at != match.end)
            continue;
        if (k > 0)
            std::swap(items[0], items[k]);
        items[0]->used = scene.sequence;
        items[0]->used_logic = scene.logic;
        if (scene.logic != items[0]->made_logic)
            items[0]->taken = true;
        if (prepare_check_on())
            prepare_check(scene, item, *items[0]);
        return *items[0];
    }
    size_t slot = items.size();
    if (items.size() >= kPreparedFew)
        for (size_t k = 0; k < items.size(); k++)
            if (!items[k]->taken && items[k]->made_logic + kPreparedUntakenAge <= scene.logic &&
                (slot == items.size() || items[k]->used < items[slot]->used))
                slot = k;
    if (slot == items.size() && slot < kPreparedPerBlock) {
        items.push_back(std::make_unique<PreparedItem>());
    } else if (slot == items.size()) {
        slot = 0;
        for (size_t k = 1; k < items.size(); k++)
            if (items[k]->used < items[slot]->used)
                slot = k;
    }
    PreparedItem &p = *items[slot];
    p.inputs.clear();
    InputWriter writer{p.inputs};
    prepare_inputs(scene, item, writer);
    p.used = scene.sequence;
    p.made_logic = p.used_logic = scene.logic;
    p.taken = false;
    prepare_item(scene, item, p);
    std::swap(items[0], items[slot]);
    scene.stats.items_prepared++;
    return *items[0];
}

/* Conservative homogeneous clip-space frustum test of an axis-aligned box [bmin, bmax] before
 * clip_matrix. Returns true only when all 8 corners lie strictly outside at least one shared
 * separating half-space of the visible target volume (with pixel, depth and w safety margins).
 * Because L(c) + margin * |w| is convex in homogeneous clip space, all 8 corners < -eps proves
 * every point of the box (even across w = 0) lies outside the visible clip cone. */
bool aabb_outside_frustum(const ZrViewParams &view, int space_w, int space_h, const float clip_matrix[16],
                          const double bmin[3], const double bmax[3]) {
    for (int i = 0; i < 16; i++)
        if (!std::isfinite(clip_matrix[i]))
            return false;
    const double sx = view.screen_scale[0], sy = view.screen_scale[1], sz = view.screen_scale[2];
    const double ox = view.screen_offset[0], oy = view.screen_offset[1], oz = view.screen_offset[2];
    if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sz) || !std::isfinite(ox) || !std::isfinite(oy) ||
        !std::isfinite(oz) || !std::isfinite(view.draw_origin[0]) || !std::isfinite(view.draw_origin[1]))
        return false;
    if (!(std::fabs(sx) > 1e-4) || !(std::fabs(sy) > 1e-4) || space_w <= 0 || space_h <= 0)
        return false;
    const double dx_orig = static_cast<double>(static_cast<int32_t>(view.draw_origin[0] * 16.0f)) * 0.0625;
    const double dy_orig = static_cast<double>(static_cast<int32_t>(view.draw_origin[1] * 16.0f)) * 0.0625;
    const double off_x = ox - dx_orig;
    const double off_y = oy - dy_orig;
    const double w_target = static_cast<double>(space_w);
    const double h_target = static_cast<double>(space_h);
    const bool test_depth = std::fabs(sz) > 1.0;

    constexpr double kMarginXY = 4.0;
    constexpr double kMarginZ = 256.0;
    constexpr double kEps = 1e-3;
    constexpr double kBehindW = -static_cast<double>(kDirectClipW);

    double base[4], ex[4], ey[4], ez[4];
    for (int j = 0; j < 4; j++) {
        const double m0 = clip_matrix[j], m1 = clip_matrix[4 + j], m2 = clip_matrix[8 + j], m3 = clip_matrix[12 + j];
        base[j] = m0 * bmin[0] + m1 * bmin[1] + m2 * bmin[2] + m3;
        ex[j] = m0 * (bmax[0] - bmin[0]);
        ey[j] = m1 * (bmax[1] - bmin[1]);
        ez[j] = m2 * (bmax[2] - bmin[2]);
    }

    uint32_t out_mask = 0x1Fu | (test_depth ? 0x60u : 0u) | 0x80u;
    for (int corner = 0; corner < 8; corner++) {
        double c[4];
        for (int j = 0; j < 4; j++) {
            c[j] = base[j] + ((corner & 1) ? ex[j] : 0.0) + ((corner & 2) ? ey[j] : 0.0) +
                   ((corner & 4) ? ez[j] : 0.0);
            if (!std::isfinite(c[j]))
                return false;
        }
        const double x = c[0], y = c[1], z = c[2], w = c[3];
        const double aw = std::fabs(w);
        uint32_t m = 0;
        if (w < kBehindW)
            m |= 0x01u;
        if (sx * x + off_x * w + kMarginXY * aw < -kEps)
            m |= 0x02u;
        if (-sx * x + (w_target - off_x) * w + kMarginXY * aw < -kEps)
            m |= 0x04u;
        if (sy * y + off_y * w + kMarginXY * aw < -kEps)
            m |= 0x08u;
        if (-sy * y + (h_target - off_y) * w + kMarginXY * aw < -kEps)
            m |= 0x10u;
        if (test_depth) {
            if (sz * z + oz * w + kMarginZ * aw < -kEps)
                m |= 0x20u;
            if (-sz * z + (16777216.0 - oz) * w + kMarginZ * aw < -kEps)
                m |= 0x40u;
        }
        if (w > 0.0 && z > w * (1.0 + 1e-4) + kEps)
            m |= 0x80u;
        out_mask &= m;
        if (out_mask == 0)
            return false;
    }
    return true;
}

/* Conservative per-item frustum culling before prepared_item / vertex-stage / GPU draw emission.
 * Never culls during shadow passes, auxiliary targets, non-camera views, free-cam draw-all,
 * break-up items, position shape-blending blocks, or blocks without valid finite bounds. */
bool item_frustum_culled(const ZrFrame *f, const Scene &scene, const ZrDrawItem &item, const Block &block,
                         const float clip_matrix[16]) {
    if (scene.shadow.open)
        return false;
    const uint32_t cam_flags = scene.view.camera.flags;
    if (!(cam_flags & ZR_VIEW_CAMERA_VALID) || (cam_flags & ZR_VIEW_CAMERA_DRAW_ALL))
        return false;
    if (item.break_up || item.role == ZR_ROLE_AUX)
        return false;
    const uint32_t family = item.family;
    if (family != ZR_FAMILY_PLAIN && family != ZR_FAMILY_ENV && family != ZR_FAMILY_ADD &&
        family != ZR_FAMILY_ADD_ENV && !(family == ZR_FAMILY_PROREAL && item.projection))
        return false;
    if (zr_step_scan::on() || alpha_check_on() || prepare_check_on())
        return false;
    int space_w = 0, space_h = 0;
    bool aux_open = false;
    zr_frame_space_size(f, &space_w, &space_h, &aux_open);
    if (aux_open)
        return false;
    const uint32_t arrays = block.info.arrays;
    if ((arrays & ZR_ARRAY_MORPH) && (block.layout & kLayoutShapeBlend) && block.shape_bytes[3] != kShapeColors &&
        block.morph_quadwords == 4u)
        return false;
    const bool skin_family = family == ZR_FAMILY_ENV || family == ZR_FAMILY_ADD_ENV || family == ZR_FAMILY_PROREAL;
    const bool wants_skin = skin_family && (arrays & ZR_ARRAY_SKIN) && block.info.joint_mode != 0;
    double bmin[3], bmax[3];
    if (wants_skin) {
        if (!item.bone_matrices || item.bone_count <= 0 || !block.skin_bounds_valid ||
            block.skin_max_bone >= static_cast<uint32_t>(item.bone_count))
            return false;
        bmin[0] = bmin[1] = bmin[2] = DBL_MAX;
        bmax[0] = bmax[1] = bmax[2] = -DBL_MAX;
        for (const Block::BoneBound &bb : block.skin_bones) {
            const float *bm = item.bone_matrices + static_cast<size_t>(bb.bone) * 16ull;
            for (int c = 0; c < 3; c++) {
                double lo = bm[12 + c], hi = bm[12 + c];
                for (int a = 0; a < 3; a++) {
                    const double m = bm[a * 4 + c];
                    const double v0 = m * static_cast<double>(bb.min[a]);
                    const double v1 = m * static_cast<double>(bb.max[a]);
                    lo += v0 < v1 ? v0 : v1;
                    hi += v0 > v1 ? v0 : v1;
                }
                if (!std::isfinite(lo) || !std::isfinite(hi))
                    return false;
                if (lo < bmin[c])
                    bmin[c] = lo;
                if (hi > bmax[c])
                    bmax[c] = hi;
            }
        }
        if (block.skin_weight_slack > 0.0f) {
            const double slack = static_cast<double>(block.skin_weight_slack);
            for (int c = 0; c < 3; c++) {
                const double mag = std::max(std::fabs(bmin[c]), std::fabs(bmax[c]));
                const double pad = slack * mag + 1e-3;
                bmin[c] -= pad;
                bmax[c] += pad;
            }
        }
        const bool face_skinned = family == ZR_FAMILY_ENV || family == ZR_FAMILY_ADD_ENV;
        if ((item.flags & ZR_ITEM_MIRROR_Y) && face_skinned) {
            const double y0 = bmin[1], y1 = bmax[1];
            bmin[1] = -y1;
            bmax[1] = -y0;
        }
    } else {
        if (!block.bounds_valid)
            return false;
        for (int c = 0; c < 3; c++) {
            bmin[c] = block.local_min[c];
            bmax[c] = block.local_max[c];
        }
    }
    return aabb_outside_frustum(scene.view, space_w, space_h, clip_matrix, bmin, bmax);
}

void record_shadow_receiver(ZrFrame *f, Scene &scene, ZrModel *model, const Block &block, const ZrDrawItem &item);
bool shadow_may_fall(const Scene &scene, const Block &block, const ZrDrawItem &item);

void draw_item(ZrFrame *f, Scene &scene, const ZrDrawItem &item) {
    ZrSceneStats &stats = scene.stats;
    stats.items++;
    ZrModel *model = item.model;
    const uint32_t family = item.family;
    if (family < ZR_FAMILY_COUNT)
        stats.items_by_family[family]++;
    ZrSceneItemRecord *record = nullptr;
    if (scene.collect_records && scene.records.size() < ZR_SCENE_RECORD_LIMIT) {
        scene.records.emplace_back();
        record = &scene.records.back();
        fill_record(*record, item);
    }
    zr_frame_scene_item(f, record ? static_cast<int32_t>(record - scene.records.data()) : -1,
                        static_cast<int>(family));
    if (!model || item.block >= model->blocks.size()) {
        stats.items_skipped++;
        return;
    }
    const Block &block = model->blocks[item.block];
    if (record) {
        std::memcpy(record->model_name, model->info.name, sizeof(record->model_name));
        std::memcpy(record->block_name, block.info.name, sizeof(record->block_name));
        record->joint_mode = static_cast<uint8_t>(block.info.joint_mode);
    }
    float clip_matrix[16];
    if (item.part_matrix)
        matrix_multiply(clip_matrix, item.part_matrix, scene.view.clip_matrix);
    else
        std::memcpy(clip_matrix, scene.view.clip_matrix, sizeof(clip_matrix));
    if (item_frustum_culled(f, scene, item, block, clip_matrix)) {
        stats.items_skipped++;
        stats.items_culled++;
        return;
    }
    const PreparedItem &p = prepared_item(scene, item);
    if (p.skip) {
        stats.items_skipped++;
        return;
    }

    const bool silhouette = family == ZR_FAMILY_TEX_ENV, drop = family == ZR_FAMILY_DROP;
    const bool proreal = family == ZR_FAMILY_PROREAL;
    const uint32_t arrays = block.info.arrays;
    const bool skinned = p.skinned, mirror = p.mirror, six_split = p.six_split;
    /* The pieces of a break-up are lit per vertex with lights of their own (break_up_colors). */
    const ZrBreakUp *break_up = item.break_up;
    const bool pixel_lit = p.pixel_lit && !break_up;
    const bool blend_colors = p.blend_colors, blend_shape = p.blend_shape;
    const uint32_t variant = p.in.variant, sides = p.in.sides;
    const float shape_weight = item.shape_weight > 1.0f ? 1.0f : item.shape_weight;

    /* The item's input with what its picture gives: the view, the matrices, the lights, the fog,
     * the scroll and the parameters the arrays of the item hold. */
    StageInput in = p.in;
    in.view = &scene.view;
    in.pixel_light = pixel_lit;
    surface_matrices(item.world_matrix ? item.world_matrix : item.part_matrix, in.world, in.normal_matrix);
    in.key = item.key;
    /* The draws of a surface's main item and of its depth pass describe the surface in the extra
     * outputs. The others, and every second strip, write their motion alone. */
    const bool surface_outputs = item.role == ZR_ROLE_MAIN || item.role == ZR_ROLE_DEPTH_PREPASS;
    std::memcpy(in.clip_matrix, clip_matrix, sizeof(in.clip_matrix));
    in.uv_scroll[0] = item.uv_scroll[0];
    in.uv_scroll[1] = item.uv_scroll[1];
    in.lights = item.lights;
    in.alpha_fade = item.alpha_fade;
    in.plane_drop = item.plane_drop;
    in.facing_drop = item.facing_drop;
    const ZrSceneLightSet *light_set = item.light_set >= 1 && item.light_set <= scene.light_sets.size()
                                           ? &scene.light_sets[item.light_set - 1]
                                           : nullptr;
    ZrGpuLighting lighting = {};
    if (pixel_lit && !six_split)
        lighting_item(in, *light_set, lighting);
    /* The shadow of the frame's shadow pass on the main items of the four families that draw the
     * picture (those that are not added to the picture), looked up at each pixel: the finished color
     * multiplied, in the records of the draws lit per pixel, and for every other draw (the map with
     * its painted light, and the draws lit by the vertex stage) through a record of its own whose
     * color is its vertices'. */
    uint32_t shade_record = 0;
    const bool receives = scene.shadow.active && item.role == ZR_ROLE_MAIN && !silhouette && !drop && !proreal &&
                          !in.flat && p.any_surface_blend;
    /* A character's or an object's surface lit by a set of the scene, or by lights of its own in the
     * six-light program, loses only what the key light gave it (ZR_GPU_LIGHT_SHADOW_SHARE): the set's
     * key light, or for the six-light program the key light of the shadow pass's set, which is light
     * 0 of its own lights. The map keeps its painted light, which the shadow darkens as a whole. */
    const int key_light = light_set ? light_set->key_light : six_split ? scene.shadow.key_light : -1;
    const bool share = receives && item.lights && key_light >= 0 && key_light <= 2 &&
                       (family == ZR_FAMILY_PLAIN || family == ZR_FAMILY_ENV || family == ZR_FAMILY_ADD ||
                        family == ZR_FAMILY_ADD_ENV) &&
                       variant != ZR_VARIANT_VERTEX_COLOR && (arrays & ZR_ARRAY_NORMALS) &&
                       !map_layout_block(*model, block);
    /* A piece of scenery on which no shadow can fall is drawn without looking one up, which is most of the work of a
     * phone's pixel. */
    static const bool looks = zr_phone_way("ZOHAR_SHADOW_REACH");
    const bool clear = looks && receives && !p.skinned && !p.blend_shape && block.bounds_valid &&
                       !shadow_may_fall(scene, block, item);
    ZrGpuLighting shade = {};
    uint32_t shade_material = kNone;
    uint16_t packed_contact = 0;
    uint32_t lighting_shadow_flags = 0;
    if (receives) {
        if (item.owner == 0 && item.transparency >= 0.99f && block.bounds_valid && scene.shadow.out &&
            !scene.shadow.out->draws.empty()) {
            record_shadow_receiver(f, scene, model, block, item);
        }
        const uint32_t owner = shadow_owner_number(scene.shadow, item.owner);
        const uint32_t share_flags = share ? ZR_GPU_LIGHT_SHADOW_SHARE : 0u;
        /* The receivers of the contact shadows: the item's key, its object, and its flags: it loses only
         * the key light's share, it belongs to an object, it is see-through (a fading model). */
        if (scene.shadow.out && scene.shadow.out->contact) {
            std::vector<uint32_t> &receivers = scene.shadow.out->receivers;
            receivers.push_back(static_cast<uint32_t>(item.key));
            receivers.push_back(static_cast<uint32_t>(item.key >> 32));
            receivers.push_back(owner);
            receivers.push_back((share ? 1u : 0u) | (item.owner != 0 ? 2u : 0u) | (item.transparency < 0.99f ? 4u : 0u) |
                                ((item.flags & ZR_ITEM_NO_CONTACT_CAST) ? 8u : 0u));
            if (item.key != 0 && item.transparency >= 0.99f) {
                const uint32_t kind = share ? 2u : 1u;
                const uint32_t obj =
                    (share || item.owner != 0) ? ((item.flags & ZR_ITEM_NO_CONTACT_CAST) ? 2u : 1u) : 0u;
                packed_contact = static_cast<uint16_t>(kind | (obj << 2) | (std::min<uint32_t>(owner, 4095u) << 4));
                scene.shadow.out->has_contact_receivers = true;
                if (obj == 1u)
                    scene.shadow.out->has_contact_casters = true;
            }
        }
        const uint32_t key = share ? static_cast<uint32_t>(key_light) : 0u;
        if (clear) {
            /* neither a record of its own nor the flags of a lit one */
        } else if (pixel_lit) {
            lighting_shadow_flags = ZR_GPU_LIGHT_SHADOW | share_flags;
            lighting.flags |= lighting_shadow_flags;
            lighting.shadow_owner = owner;
            lighting.shadow_key = key;
        } else {
            /* A record of its own whose color is the vertices'. With the key light's share it holds
             * the item's lights and, per run (shade_run), the run's material color M. */
            if (share && six_split)
                lighting_six(in, shade);
            else if (share)
                lighting_item(in, *light_set, shade);
            for (int c = 0; c < 3; c++)
                shade.material[c] = 1.0f;
            shade.program = ZR_GPU_LIGHT_PROGRAM_SHADE;
            const uint32_t own_flag =
                (share && six_split && item.lights)
                    ? (item.lights->program == ZR_LIGHT_PROGRAM_FIELD ? ZR_GPU_LIGHT_FIELD : ZR_GPU_LIGHT_SIX_SPLIT)
                    : 0u;
            shade.flags = ZR_GPU_LIGHT_SHADOW | share_flags | own_flag;
            shade.point_count = 0;
            shade.shadow_owner = owner;
            shade.shadow_key = key;
            shade_record = zr_frame_scene_lighting(f, &shade);
            zr_frame_scene_lighting_number(f, 0);
        }
    }
    /* The run's fields of the item's input: its colors, highlight terms, texture window, scroll and
     * arrays. A run on the card whose material is that of the run before reads none of them, so they
     * are put in where something reads them, and in_run names the run whose fields it holds. */
    const PreparedRun *in_run = nullptr;
    auto run_input = [&](const PreparedRun &q) {
        if (in_run == &q)
            return;
        in_run = &q;
        in.six_program = q.six_program;
        in.fade_specular = q.fade_specular;
        in.distance_fade[0] = q.distance_fade[0];
        in.distance_fade[1] = q.distance_fade[1];
        std::memcpy(in.point, q.point, sizeof(in.point));
        /* The scroll of the run's material: the first layer's, and the second layer's. */
        const float *scroll = item.material_scroll && q.material < item.material_count
                                  ? item.material_scroll + q.material * 4ull
                                  : nullptr;
        for (int k = 0; k < 2; k++) {
            in.uv_scroll[k] = scroll ? scroll[k] : item.uv_scroll[k];
            in.second_scroll[k] = scroll ? scroll[2 + k] : 0.0f;
            in.second_scale[k] = q.second_scale[k];
        }
        in.u_scale = q.map[0];
        in.u_offset = q.map[1];
        in.v_scale = q.map[2];
        in.v_offset = q.map[3];
        std::memcpy(in.multiply_color, q.multiply_color, sizeof(in.multiply_color));
        std::memcpy(in.material_color, q.material_color, sizeof(in.material_color));
        std::memcpy(in.specular, q.specular, sizeof(in.specular));
        std::memcpy(in.specular_color, q.specular_color, sizeof(in.specular_color));
        in.squarings = q.squarings;
        in.positions = q.positions;
        in.tex_t = q.tex_t;
        in.normals = q.normals;
        in.float_colors = q.float_colors;
        in.byte_colors = q.byte_colors;
        in.normal_indices = q.normal_indices;
        in.face_normals = q.face_normals;
        in.reflection_u_scale = q.reflection_map[0];
        in.reflection_u_offset = q.reflection_map[1];
        in.reflection_v_scale = q.reflection_map[2];
        in.reflection_v_offset = q.reflection_map[3];
        in.reflection_color = q.reflection_color;
        in.emboss_vectors = q.emboss_vectors;
        in.emboss_scale = q.emboss_scale;
        in.depth_offset = q.depth_offset;
    };
    auto shade_run = [&](const PreparedRun &q) {
        const uint32_t material = q.material;
        if (!share || !shade_record || material == shade_material)
            return;
        run_input(q);
        shade_material = material;
        /* The six-light program's lights are the run's own: its material may have lights of its own. */
        if (six_split)
            lighting_six(in, shade);
        for (int c = 0; c < 3; c++)
            shade.material[c] = in.material_color[c];
        shade_record = zr_frame_scene_lighting(f, &shade);
    };
    /* The frame's records of the item's runs, made again only when a run's material differs from
     * the run's before it: the run itself and its highlight strip. */
    uint32_t lit_material = kNone, lit_run = 0, lit_highlight = 0;
    bool lit_receives = false;
    auto light_run = [&](const PreparedRun &q, bool run_receives) {
        const uint32_t material = q.material;
        if (material == lit_material && run_receives == lit_receives)
            return;
        run_input(q);
        lit_material = material;
        lit_receives = run_receives;
        if (six_split)
            lighting_six(in, lighting);
        if (run_receives)
            lighting.flags |= lighting_shadow_flags;
        else
            lighting.flags &= ~(ZR_GPU_LIGHT_SHADOW | ZR_GPU_LIGHT_SHADOW_SHARE);
        /* The routines of the six-light program by material: the highlight of the first strip, and
         * the highlight strip. */
        /* The field program's environment routine has no highlight in its first strip, and the
         * routines of the variant are its LIGHT routine. */
        const bool field = in.lights && in.lights->program == ZR_LIGHT_PROGRAM_FIELD;
        const bool six_highlight = in.six_program == ZR_MATERIAL_PROGRAM_HIGHLIGHT ||
                                   (in.six_program == ZR_MATERIAL_PROGRAM_ENVIRONMENT && !field);
        const bool six_strip = in.six_program == ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP;
        lighting_run(in, six_highlight ? ZR_GPU_LIGHT_PROGRAM_HIGHLIGHT
                         : six_strip || field ? ZR_GPU_LIGHT_PROGRAM_LIGHT
                                              : variant - ZR_VARIANT_LIGHT,
                     lighting);
        lit_run = zr_frame_scene_lighting(f, &lighting);
        lighting.program = ZR_GPU_LIGHT_PROGRAM_HIGHLIGHT_STRIP;
        lit_highlight = variant == ZR_VARIANT_SPECULAR_TWO_STRIPS || six_strip ? zr_frame_scene_lighting(f, &lighting) : 0;
    };

    const float *fog_color = item.fog ? item.fog->color : scene.view.fog_color;
    const float *fog_params = item.fog ? item.fog->params : scene.view.fog_params;
    std::memcpy(in.fog_params, fog_params, sizeof(in.fog_params));
    in.fog_value = fog_color[3];
    ZrLightParams run_lights;

    const ZrHighlightParams *extra = item.highlight;
    static const float kWholeWindow[4] = {0.0f, 1.0f, 0.0f, 1.0f};
    std::memcpy(in.reflection_window, extra ? extra->reflection_window : kWholeWindow, sizeof(in.reflection_window));
    in.reflection_rotation = extra ? extra->reflection_rotation : nullptr;
    uint32_t bad_joints = 0;

    /* The projected texture: the block's space to the projector's through the part. */
    float projector[16];
    if (proreal) {
        if (item.part_matrix)
            matrix_multiply(projector, item.part_matrix, item.projection->matrix);
        else
            std::memcpy(projector, item.projection->matrix, sizeof(projector));
        in.projector = projector;
        std::memcpy(in.projection_window, item.projection->uv_window, sizeof(in.projection_window));
    } else if (item.screen_sample) {
        in.screen_sample = true;
        std::memcpy(in.screen_window, item.screen_sample->uv_window, sizeof(in.screen_window));
    }

    /* The stage on the card: every family with every program, the shape blend and the joints, for
     * a block whose arrays the card holds. Stay here: a block with wide normals (card_block), and a
     * skinned item whose block names a joint beyond the item's matrices (the report of such
     * references needs the processor's sums). The record says where the stage ran and why. */
    CardBlock *card = nullptr;
    int32_t card_item = -1;
    /* The material record of the item's runs with the material card_material_of. */
    uint32_t card_material_of = kNone, card_material = 0;
    const bool card_compare = scene.card_mode == ZR_VERTEX_STAGE_COMPARE;
    int stage = ZR_ITEM_STAGE_PROCESSOR;
    if (scene.card_mode != ZR_VERTEX_STAGE_PRECISE && !break_up) {
        card = card_block(f, scene, model, item.block, &stage);
        if (card && skinned && card->max_joint >= static_cast<uint32_t>(item.bone_count)) {
            card = nullptr;
            stage = ZR_ITEM_STAGE_JOINTS;
        }
    }
    /* What the item's record on the card says beside the StageInput, and the most vertices a frame's
     * card output holds. */
    CardItem card_input;
    uint64_t limit = 0;
    if (card) {
        limit = zr_vstage::frame_vertex_limit(zr_frame_vstage_context(zr_frame_context(f)));
        card_input.program = p.card_program;
        card_input.raw_point_normals = p.raw_point_normals;
        card_input.skinned = skinned;
        card_input.mirror = mirror;
        card_input.blend = blend_colors ? 1 : blend_shape ? 2 : 0;
        card_input.lanes = p.shape_lanes;
        card_input.shape_weight = shape_weight;
        card_input.joint_mode = block.info.joint_mode;
        card_input.bones = item.bone_matrices;
        card_input.bone_count = skinned ? static_cast<uint32_t>(item.bone_count) : 0;
    }

    /* What moved the item's vertices since the frame before. The silhouette draws into an
     * auxiliary target, which has no motion output. */
    zr_history::Previous previous;
    zr_history::Inputs now;
    if (!silhouette && (scene.want_motion || zr_step_scan::on())) {
        now.clip = in.clip_matrix;
        now.part = item.part_matrix;
        now.screen = zr_history::screen_of(scene.view);
        now.bones = skinned ? item.bone_matrices : nullptr;
        now.bone_count = skinned ? static_cast<uint32_t>(item.bone_count) : 0;
        now.shape_weight = blend_shape ? shape_weight : 0.0f;
        now.mirror = mirror;
        if (scene.want_motion)
            previous = zr_history::note_item(scene.view, scene.view_continues, item.key, item.pass, now);
        if (zr_step_scan::on())
            zr_step_scan::item(item.key, item.pass, scene.view.camera.id, model->info.name, block.info.name, item.part_matrix,
                               now.bones, now.bone_count, now.shape_weight, item.uv_scroll, item.transparency,
                               item.multiply_color);
    }
    if (previous.kind == zr_history::kNone)
        stats.items_without_previous++;
    else if (previous.camera_only)
        stats.items_camera_only++;
    else
        stats.items_matched++;
    if (previous.kind == zr_history::kStill)
        stats.items_still++;
    /* The positions before the clip product are this frame's: only the clip product and the
     * screen are those of the frame before. */
    const bool pose = previous.kind == zr_history::kMoved && same_pose(previous, now);

    if (record && p.record_textured) {
        record->image = p.record_image;
        record->textured = 1;
    }
    prewarm_scenery_levels(scene, item, item.texture_set, p.runs);
    /* The card run whose draw is the frame's last command, with its second strip as a layer of it
     * or none: a run after it with the same draw continues that command (zr_frame_card_continue). */
    const PreparedRun *continued = nullptr;
    bool continued_second = false, continued_layered = false;
    static const bool steps_on = zr_phone_way("ZOHAR_RUN_STEPS");
    const bool steps = steps_on && !alpha_check_on();
    for (size_t r = 0; r < p.runs.size(); r++) {
        /* The strips that only lengthen the draw of the strip before them, all at once. */
        if (steps && continued && p.steps[r].follow) {
            const RunStep &s = p.steps[r];
            if (card_add_followers(f, *zr_frame_vstage(f), &s, continued_second, limit, family, variant)) {
                const uint32_t k = s.follow, triangles = s.vertices - 2 * k;
                stats.runs += k;
                stats.vertices_in += s.vertices;
                stats.triangles_in += triangles;
                stats.untextured_runs += s.untextured;
                if (record) {
                    record->strips += k;
                    record->vertices += s.vertices;
                    record->triangles_in += triangles;
                }
                if (blend_colors || blend_shape)
                    stats.vertices_blended += s.vertices;
                if (skinned)
                    stats.vertices_skinned += s.vertices;
                stats.vertices_card += s.vertices;
                stats.runs_card += k;
                stats.triangles_card += triangles;
                stats.draws += k;
                if (continued_layered) {
                    stats.second_layers += k;
                    (continued->reflect ? stats.reflection_strips : stats.highlight_strips) += k;
                }
                r += k - 1;
                continue;
            }
        }
        const PreparedRun &pr = p.runs[r];
        const uint32_t n = pr.n;
        /* A broken-up item draws the first strip of an emboss run alone (break_up_colors). */
        const bool emboss = pr.emboss_vectors != nullptr;
        if (pr.third && break_up)
            continue;
        if (six_split && item.material_lights && pr.material < item.material_count) {
            const ZrLightParams *own = item.material_lights[pr.material];
            if (own) {
                run_lights = *own;
                std::memcpy(run_lights.camera, item.lights->camera, sizeof(run_lights.camera));
                in.lights = &run_lights;
            } else {
                in.lights = item.lights;
            }
        }
        if (pr.none)
            continue;
        stats.runs++;
        stats.vertices_in += n;
        if (record) {
            record->strips++;
            record->vertices += n;
        }
        if (n < 3)
            continue;
        stats.triangles_in += n - 2;
        if (record)
            record->triangles_in += n - 2;
        stats.untextured_runs += pr.untextured;
        const PreparedRun *before = continued;
        const bool before_second = continued_second, before_layered = continued_layered;
        continued = nullptr;

        /* The run's texture and its second strip. Its colors, highlight terms and arrays go into the
         * item's input where something reads them (run_input). */
        const ZrState &state = pr.state;
        const uint32_t local = pr.local;
        const bool reflect = pr.reflect, six_second = pr.six_second && !(emboss && break_up);
        /* The emboss routine draws both sides. */
        const uint32_t run_sides = emboss ? static_cast<uint32_t>(ZR_SIDES_BOTH) : sides;
        /* The strips whose second vertices carry their own color and coordinates. */
        const bool own_second = reflect || six_second;
        const bool two_strips = variant == ZR_VARIANT_SPECULAR_TWO_STRIPS;
        const bool second_strip = two_strips || own_second;
        const bool second_lit = pr.second_lit;

        if (blend_colors || blend_shape)
            stats.vertices_blended += n;
        if (skinned)
            stats.vertices_skinned += n;
        /* What the run's vertices go through on the processor: for its stage there and the check of
         * the card's alpha ranges. */
        auto run_prepare = [&]() {
            RunPrepare prepare;
            if (blend_colors || blend_shape) {
                prepare.targets = reinterpret_cast<const float *>(model->section[kSecMorph]) +
                                  (block.first[7] + static_cast<uint64_t>(local) * block.morph_quadwords) * 4ull;
                prepare.blend_colors = blend_colors;
                prepare.blend_shape = blend_shape;
                prepare.shape_weight = shape_weight;
                prepare.shape_lanes = p.shape_lanes;
            }
            if (skinned) {
                prepare.skinned = true;
                prepare.joint_indices = model->section[kSecJointIndices] + (block.first[5] + local) * 4ull;
                prepare.joint_weights =
                    reinterpret_cast<const float *>(model->section[kSecJointWeights]) + (block.first[6] + local) * 4ull;
                prepare.joint_mode = block.info.joint_mode;
                prepare.bones = item.bone_matrices;
                prepare.bone_count = static_cast<uint32_t>(item.bone_count);
                prepare.mirror = mirror;
            }
            prepare.raw_point_normals = p.raw_point_normals;
            return prepare;
        };

        /* A run on the card: its record, and a draw of its part of the card's output with the
         * run's state, then the same for its second strip. The card decides which triangles are
         * kept and counts them per item: its counts complete the record and the counters when they
         * come back. In the comparison the run is drawn from the processor's stage below, and the
         * card computes it beside. */
        bool card_run = false;
        uint32_t card_second = zr_vstage::kNone;
        /* A run whose blend can take factors above 1.0 stays here: the device draws its pixels above
         * 1.0 in pairs of draws in the order of its triangles, and joins the triangles that do not
         * overlap only where it sees the vertices. On the card that is a pair of draws per triangle. */
        bool above_one = false;
        if (card && !card_compare) {
            above_one = zr_frame_blend_above_one(f, &state, pr.range[0], pr.range[1]);
            if (above_one)
                stats.runs_above_one++;
        }
        if (card && !above_one) {
            zr_vstage::Frame &cf = *zr_frame_vstage(f);
            if (static_cast<uint64_t>(cf.vertices) + cf.seconds + n * (second_strip ? 2ull : 1ull) <= limit) {
                if (card_item < 0) {
                    run_input(pr);
                    if (scene.card_view < 0)
                        scene.card_view = static_cast<int32_t>(card_add_view(cf, scene.view));
                    card_item = static_cast<int32_t>(
                        card_add_item(cf, in, static_cast<uint32_t>(scene.card_view), sides, card_input,
                                      scene.want_motion));
                    if (scene.want_motion && previous.kind == zr_history::kMoved) {
                        card_add_previous(cf, static_cast<uint32_t>(card_item), previous, pose, card_input);
                        cf.motion = true;
                    }
                    stats.items_card++;
                    if (scene.collect_records) {
                        /* The card's counts of the item's triangles complete its record later. */
                        scene.card_item_records.push_back(
                            record ? static_cast<uint32_t>(record - scene.records.data()) : zr_vstage::kNone);
                        if (!card_compare && cf.serial == 0) {
                            cf.count_triangles = true;
                            cf.serial = zr_vstage::next_serial(zr_frame_vstage_context(zr_frame_context(f)));
                            scene.card_serial = cf.serial;
                        }
                    }
                }
                /* A third strip has the image of the second register set: a record of its own. */
                const uint32_t material_key = pr.material * 2 + (pr.third ? 1u : 0u);
                if (material_key != card_material_of) {
                    run_input(pr);
                    card_material = card_add_material(cf, in);
                    card_material_of = material_key;
                }
                const CardPlace place =
                    card_add_run(cf, static_cast<uint32_t>(card_item), *card, local, n, in, card_material, run_sides,
                                 family, variant, second_strip ? (six_second ? 3u : reflect ? 2u : 1u) : 0u,
                                 pr.keep_beyond, pr.keep_sloped);
                card_second = place.second;
                cf.variant = scene.card_mode == ZR_VERTEX_STAGE_VERY_FAST ? zr_vstage::kNative : zr_vstage::kInteger;
                cf.compare = card_compare;
                cf.compare_native = card_compare && scene.card_native;
                stats.vertices_card += n;
                stats.runs_card++;
                stats.triangles_card += n - 2;
                card_run = true;
                if (!card_compare) {
                    /* A run with the draw of the run before it, whose draw is still the frame's last
                     * command: the same calls would only extend that command. */
                    if (before && before_second == second_strip && pr.material == before->material &&
                        pr.range[0] == before->range[0] && pr.range[1] == before->range[1] &&
                        same_state_bytes(pr.state, before->state) &&
                        (!second_strip ||
                         (pr.second_lit == before->second_lit && pr.reflect == before->reflect &&
                          pr.range[2] == before->range[2] && pr.range[3] == before->range[3] &&
                          same_state_bytes(pr.second_state, before->second_state))) &&
                        !alpha_check_on() && zr_frame_card_continue(f, place.first_index, (n - 2) * 3)) {
                        stats.draws++;
                        if (before_layered) {
                            stats.second_layers++;
                            if (reflect)
                                stats.reflection_strips++;
                            else
                                stats.highlight_strips++;
                        }
                        continued = &pr;
                        continued_second = second_strip;
                        continued_layered = before_layered;
                        continue;
                    }
                    /* The ranges of the alpha bytes of the strip and its second strip (prepare_item). */
                    const int range[4] = {pr.range[0], pr.range[1], pr.range[2], pr.range[3]};
                    int left_out[2] = {0, 0};
                    const bool run_receives = receives && surface_blend(state.blend);
                    zr_frame_scene_state(f, &state);
                    zr_frame_scene_surface_outputs(f, surface_outputs);
                    zr_frame_scene_reflect(f, pr.reflect_share);
                    zr_frame_scene_contact(f, run_receives ? packed_contact : 0);
                    const ZrGpuTextureLevels levels = levels_for_run(scene, item, item.texture_set, pr);
                    zr_frame_scene_texture_levels(f, &levels);
                    if (pixel_lit && !emboss) {
                        light_run(pr, run_receives);
                        zr_frame_scene_lighting_number(f, lit_run);
                    }
                    if (run_receives) {
                        shade_run(pr);
                        if (shade_record)
                            zr_frame_scene_lighting_number(f, shade_record);
                    }
                    /* The second strip as the second layer of the run's draw where it can be, else as a
                     * draw of its own after it. The highlight strip is lit per pixel with its run, the
                     * reflection strip keeps the coordinates of its vertices. */
                    bool layered = false;
                    ZrState second_state;
                    if (second_strip) {
                        second_state = pr.second_state;
                        layered = zr_frame_scene_second(f, &second_state, pixel_lit && second_lit ? lit_highlight : 0,
                                                        range[2], range[3], range[0], range[1]);
                    }
                    left_out[0] = zr_frame_card_draw(f, place.first_index, (n - 2) * 3, false, 0, range[0], range[1]);
                    zr_frame_scene_texture_levels(f, nullptr);
                    zr_frame_scene_second(f, nullptr, 0);
                    zr_frame_scene_surface_outputs(f, false);
                    zr_frame_scene_reflect(f, 0);
                    zr_frame_scene_contact(f, 0);
                    zr_frame_scene_lighting_number(f, pixel_lit && second_lit ? lit_highlight : 0);
                    stats.draws++;
                    if (layered) {
                        stats.second_layers++;
                        if (reflect)
                            stats.reflection_strips++;
                        else
                            stats.highlight_strips++;
                    } else if (second_strip) {
                        zr_frame_scene_state(f, &second_state);
                        left_out[1] = zr_frame_card_draw(
                            f, place.first_index, (n - 2) * 3, true,
                            static_cast<int64_t>(place.second) - static_cast<int64_t>(place.first), range[2], range[3]);
                        stats.draws++;
                        if (reflect)
                            stats.reflection_strips++;
                        else
                            stats.highlight_strips++;
                    }
                    zr_frame_scene_lighting_number(f, 0);
                    if (alpha_check_on()) {
                        run_input(pr);
                        alpha_check_run(scene, in, n, run_prepare(), two_strips, own_second, range, left_out, model);
                    }
                    if (!second_strip || layered) {
                        continued = &pr;
                        continued_second = second_strip;
                        continued_layered = layered;
                    }
                    continue;
                }
            } else {
                stage = ZR_ITEM_STAGE_ROOM;
            }
        }

        run_input(pr);
        const RunPrepare prepare = run_prepare();
        const float *raw = in.positions;
        bad_joints += stage_prepare(scene, in, n, prepare);
        /* A break-up takes the strip apart into its triangles, three vertices each. */
        const uint32_t count =
            break_up ? break_up_run(scene, in, n, *break_up, break_up->run_counts ? break_up->run_counts[pr.run] : 0)
                     : n;
        const bool run_lit = pixel_lit && !emboss && !run_has_wide_normal(in, count);
        in.pixel_light = run_lit;

        scene.strip.resize(count);
        scene.clip.resize(count);
        if (two_strips)
            scene.highlight.resize(count);
        if (second_strip)
            scene.second.resize(count);
        const bool unsnapped = zr_frame_unsnapped(f);
        scene.xyz.resize(static_cast<size_t>(count) * 3);
        /* The positions of now with their fraction, for the motion. */
        float *now_xy = nullptr;
        if (previous.kind == zr_history::kMoved) {
            scene.now_xy.resize(static_cast<size_t>(count) * 2);
            now_xy = scene.now_xy.data();
        }
        scene.beyond.resize(count);
        stage_positions(in, count, scene.strip.data(), scene.clip.data(), now_xy, scene.beyond.data(), scene.xyz.data(),
                        unsnapped);
        if (break_up)
            break_up_colors(in, count, scene.clip.data(), scene.strip.data(), own_second ? scene.second.data() : nullptr);
        else
            stage_colors(in, count, scene.clip.data(), scene.strip.data(), two_strips ? scene.highlight.data() : nullptr,
                         own_second ? scene.second.data() : nullptr);
        const uint8_t *skip = nullptr;
        if (run_sides != ZR_SIDES_BOTH) {
            scene.skip.resize(count);
            stage_face_test(in, count, scene.skip.data());
            skip = scene.skip.data();
        }
        if (in.plane_drop) {
            if (!skip)
                scene.skip.assign(count, 0);
            stage_plane_drop(in, count, scene.skip.data());
            skip = scene.skip.data();
        }
        if (in.facing_drop) {
            if (!skip)
                scene.skip.assign(count, 0);
            stage_facing_drop(in, count, scene.skip.data());
            skip = scene.skip.data();
        }
        if (!pr.keep_beyond &&
            std::any_of(scene.beyond.begin(), scene.beyond.end(), [](uint16_t b) { return (b & 1u) != 0; })) {
            if (!skip)
                scene.skip.assign(count, 0);
            stage_ground_guard(in, count, scene.beyond.data(), scene.skip.data(), pr.keep_sloped);
            skip = scene.skip.data();
        }
        if (card_run) {
            /* The comparison: the processor's device vertices and flags in the card's order, and
             * those of the second strip (0 where the vertex is outside the clip volume, as the
             * card writes them: the processor leaves such vertices of a second strip unwritten,
             * and no triangle that is drawn uses them). */
            zr_vstage::Frame &cf = *zr_frame_vstage(f);
            const size_t at = cf.expected.size();
            cf.expected.resize(at + count);
            cf.expected_flags.resize(at + count);
            for (uint32_t i = 0; i < count; i++) {
                zr_frame_convert(&scene.strip[i], &cf.expected[at + i]);
                if (!scene.clip[i]) {
                    cf.expected[at + i].x = scene.xyz[i * 3];
                    cf.expected[at + i].y = scene.xyz[i * 3 + 1];
                    cf.expected[at + i].z = scene.xyz[i * 3 + 2];
                }
                const bool frustum_drop =
                    i >= 2 && ((scene.beyond[i] & scene.beyond[i - 1] & scene.beyond[i - 2]) & kFrustumOutMask) != 0;
                cf.expected_flags[at + i] =
                    static_cast<uint8_t>((scene.clip[i] ? 1 : 0) | ((skip && skip[i]) || frustum_drop ? 2 : 0));
            }
            if (card_second != zr_vstage::kNone) {
                cf.expected_second.resize(cf.seconds);
                for (uint32_t i = 0; i < count; i++) {
                    Zr2dVertex second = {};
                    if (!scene.clip[i]) {
                        second = own_second ? scene.second[i] : scene.strip[i];
                        if (!own_second)
                            second.rgba = scene.highlight[i];
                    }
                    zr_frame_convert(&second, &cf.expected_second[card_second + i]);
                    if (!scene.clip[i]) {
                        cf.expected_second[card_second + i].x = scene.xyz[i * 3];
                        cf.expected_second[card_second + i].y = scene.xyz[i * 3 + 1];
                        cf.expected_second[card_second + i].z = scene.xyz[i * 3 + 2];
                    }
                }
            }
        }
        scene.triangles.clear();
        uint32_t rejected = 0, culled = 0;
        if (break_up)
            break_up_assemble(scene.clip.data(), scene.beyond.data(), skip, count, scene.triangles, rejected);
        else
            stage_assemble(scene.clip.data(), scene.beyond.data(), skip, count, scene.triangles, rejected, culled);
        stats.triangles_rejected += rejected;
        stats.triangles_culled += culled;
        stats.triangles_out += n - 2 - rejected - culled;
        if (record)
            record->triangles_out += n - 2 - rejected - culled;
        if (scene.triangles.empty())
            continue;
        if (record)
            record->drawn = 1;
        /* What the extra outputs know of the vertices. The silhouette draws into an auxiliary
         * target, which has none. */
        const ZrGpuSurface *surface = nullptr;
        if (!silhouette) {
            scene.surface.resize(count);
            stage_previous(scene, break_up ? zr_history::Previous{} : previous, pose, in, prepare, raw, count, now_xy,
                           scene.xyz.data(), scene.surface.data());
            stage_surface(in, count, scene.clip.data(), mirror, scene.surface.data());
            surface = scene.surface.data();
        }
        const bool run_receives = receives && surface_blend(state.blend);
        zr_frame_scene_state(f, &state);
        zr_frame_scene_surface_outputs(f, surface_outputs);
        zr_frame_scene_reflect(f, pr.reflect_share);
        zr_frame_scene_contact(f, run_receives ? packed_contact : 0);
        const ZrGpuTextureLevels levels = levels_for_run(scene, item, item.texture_set, pr);
        zr_frame_scene_texture_levels(f, &levels);
        if (run_lit) {
            light_run(pr, run_receives);
            zr_frame_scene_lighting_number(f, lit_run);
        }
        if (run_receives) {
            shade_run(pr);
            if (shade_record)
                zr_frame_scene_lighting_number(f, shade_record);
        }
        /* The second strip goes over the first: the same vertices with the color of the
         * highlight, or with the reflection's coordinates and color. It is the second layer of the
         * run's draw where it can be, else a draw of its own after it. */
        bool layered = false;
        ZrState second_state;
        if (second_strip) {
            if (!own_second) {
                for (uint32_t i = 0; i < count; i++) {
                    scene.second[i] = scene.strip[i];
                    scene.second[i].rgba = scene.highlight[i];
                }
            }
            second_state = pr.second_state;
            /* The alphas of the vertices that triangles draw: those inside the clip volume. */
            int first_low = 255, first_high = 0, alpha_low = 255, alpha_high = 0;
            for (uint32_t i = 0; i < count; i++) {
                if (scene.clip[i])
                    continue;
                first_low = std::min<int>(first_low, static_cast<int>(scene.strip[i].rgba >> 24));
                first_high = std::max<int>(first_high, static_cast<int>(scene.strip[i].rgba >> 24));
                alpha_low = std::min<int>(alpha_low, static_cast<int>(scene.second[i].rgba >> 24));
                alpha_high = std::max<int>(alpha_high, static_cast<int>(scene.second[i].rgba >> 24));
            }
            layered = zr_frame_scene_second(f, &second_state, run_lit && second_lit ? lit_highlight : 0, alpha_low,
                                            alpha_high, first_low, first_high);
        }
        zr_frame_scene_indexed(f, scene.strip.data(), static_cast<int>(count), scene.triangles.data(),
                               static_cast<int>(scene.triangles.size()), scene.xyz.data(), surface,
                               layered ? scene.second.data() : nullptr);
        zr_frame_scene_texture_levels(f, nullptr);
        zr_frame_scene_second(f, nullptr, 0);
        zr_frame_scene_surface_outputs(f, false);
        zr_frame_scene_reflect(f, 0);
        zr_frame_scene_contact(f, 0);
        zr_frame_scene_lighting_number(f, 0);
        in.pixel_light = pixel_lit;
        stats.draws++;
        if (layered) {
            stats.second_layers++;
            if (reflect)
                stats.reflection_strips++;
            else
                stats.highlight_strips++;
        } else if (second_strip) {
            /* The clip and face tests are the same, so are the triangles. The highlight strips are lit
             * per pixel with their run, the reflection strip and the environment strip keep the color
             * and the coordinates of their vertices. */
            zr_frame_scene_state(f, &second_state);
            zr_frame_scene_lighting_number(f, run_lit && second_lit ? lit_highlight : 0);
            zr_frame_scene_indexed(f, scene.second.data(), static_cast<int>(count), scene.triangles.data(),
                                   static_cast<int>(scene.triangles.size()), scene.xyz.data(), surface);
            zr_frame_scene_lighting_number(f, 0);
            stats.draws++;
            if (reflect)
                stats.reflection_strips++;
            else
                stats.highlight_strips++;
        }
    }
    if (record)
        record->stage = static_cast<uint8_t>(stage);
    stats.items_by_stage[stage]++;
    if (bad_joints && first_report(kReportBadJoint, family))
        zlog_write(log_channel(), ZLOG_WARN,
                   "'%s' of '%s' has %u joint references beyond the %d bone matrices of its item: they were left "
                   "out of the sums",
                   block.info.name, model->info.name, bad_joints, item.bone_count);
}

} // namespace

bool zr_scene_alpha_product(double k, double c_low, double c_high, double limit, int margin, int *low, int *high) {
    *low = 0;
    *high = 255;
    /* The product of two floats is exact in a double. A rounding of it to a float, in any mode,
     * cannot pass the whole number below or above it, and color_byte cuts a value from 0 on
     * toward zero and gives the limit itself from the limit on, so the floor and the ceiling of
     * the exact products bound what the stage writes. The ends of c give the ends of the
     * product. Below 0 a value of -1 or less wraps to a high byte. */
    const double a = k * c_low, b = k * c_high;
    if (!(a >= 0.0) || !(b >= 0.0) || !(limit >= 0.0) || !(limit <= 255.0))
        return false;
    /* Both ends lie in 0 to 255 here, where the cut of a cast is the floor and one more than it, where
     * it is below the value, the ceiling. */
    const double nearest = std::min(std::min(a, b), limit), farthest = std::min(std::max(a, b), limit);
    const int floor_nearest = static_cast<int>(nearest), cut_farthest = static_cast<int>(farthest);
    const double ceil_farthest = cut_farthest + (cut_farthest < farthest ? 1.0 : 0.0);
    *low = std::max(0, floor_nearest - margin);
    *high = static_cast<int>(std::min(ceil_farthest + margin, limit));
    return true;
}

void zr_scene_alpha_check_enable(bool on) {
    alpha_check_state.store(on ? 1 : 0, std::memory_order_relaxed);
}

void zr_scene_alpha_check_totals(ZrAlphaCheck *out) {
    out->strips = alpha_check_strips.load(std::memory_order_relaxed);
    out->vertices = alpha_check_vertices.load(std::memory_order_relaxed);
    out->outside = alpha_check_outside.load(std::memory_order_relaxed);
    out->left_out = alpha_check_left_out.load(std::memory_order_relaxed);
    out->left_out_outside = alpha_check_left_out_outside.load(std::memory_order_relaxed);
}

/* ---- Assets ---- */

ZrModel *zr_model_open(ZrContext *c, ZfsSystem *fs, const uint8_t key[16]) {
    if (!fs || !key)
        return nullptr;
    ZrModel *m = new ZrModel();
    m->context = c;
    if (!open_twin_by_key(fs, key, m->bytes, "model")) {
        delete m;
        return nullptr;
    }
    return finish_model(m);
}

ZrModel *zr_model_open_path(ZrContext *c, ZfsSystem *fs, const char *game_path) {
    uint8_t key[16];
    if (!fs || !game_path || !twin_key_of_path(fs, game_path, key))
        return nullptr;
    return zr_model_open(c, fs, key);
}

ZrModel *zr_model_open_memory(ZrContext *c, const void *twin, size_t size) {
    if (!twin)
        return nullptr;
    ZrModel *m = new ZrModel();
    m->context = c;
    m->bytes.copy(twin, size);
    return finish_model(m);
}

void zr_model_close(ZrModel *model) {
    if (!model)
        return;
    /* The arrays the card holds go back to the arena once the frame being built is submitted. */
    if (model->context && !model->card.empty()) {
        zr_vstage::Context *vc = zr_frame_vstage_context(model->context);
        const uint64_t submitted = zr_context_submitted(model->context);
        for (const CardBlock &cb : model->card)
            if (cb.state == 1)
                zr_vstage::arena_free(vc, cb.offset, cb.words, submitted);
    }
    if (model->prepared)
        forget_prepared(model->prepared);
    model->bytes.release();
    delete model;
}

void zr_model_info(const ZrModel *model, ZrModelInfo *out) {
    *out = model->info;
}

int zr_model_block(const ZrModel *model, uint32_t block, ZrModelBlockInfo *out) {
    if (block >= model->blocks.size())
        return Z_ERROR_RANGE;
    *out = model->blocks[block].info;
    return Z_OK;
}

int zr_model_material(const ZrModel *model, uint32_t material, ZrModelMaterialInfo *out) {
    if (material >= model->materials.size())
        return Z_ERROR_RANGE;
    const Material &m = model->materials[material];
    out->flags = m.flags;
    out->textured = m.texture.mode != 0;
    out->alpha_test_hint = m.texture.mode != 0 && m.texture.alpha_from_texture != 0;
    std::memcpy(out->color, m.color, sizeof(out->color));
    std::memcpy(out->specular, m.specular, sizeof(out->specular));
    out->specular_exponent = m.specular_exponent;
    out->alpha_scale = m.alpha_scale;
    out->kind = m.kind;
    out->blend = m.blend;
    out->blend_second = m.blend_second;
    out->blend_second_fix = m.blend_second_fix;
    out->value1 = m.value1;
    std::memcpy(out->window, m.window, sizeof(out->window));
    out->second_textured = m.reflection.mode != 0;
    for (int k = 0; k < 4; k++) {
        out->scroll_slot[k] = m.scroll_slot[k];
        out->scroll_scale[k] = m.scroll_scale[k];
    }
    out->fade_start = m.fade_start;
    out->fade_range = m.fade_range;
    out->opacity_slot = m.opacity_slot;
    return Z_OK;
}

const float *zr_model_matrix(const ZrModel *model, uint32_t index) {
    if (index >= model->section_count[kSecMatrices])
        return nullptr;
    return reinterpret_cast<const float *>(model->section[kSecMatrices]) + index * 16ull;
}

int zr_model_block_skin(const ZrModel *model, uint32_t block, const uint8_t **indices_out, const float **weights_out) {
    if (block >= model->blocks.size())
        return Z_ERROR_RANGE;
    const Block &b = model->blocks[block];
    if (!(b.info.arrays & ZR_ARRAY_SKIN))
        return Z_ERROR_NOT_FOUND;
    if (indices_out)
        *indices_out = model->section[kSecJointIndices] + b.first[5] * 4ull;
    if (weights_out)
        *weights_out = reinterpret_cast<const float *>(model->section[kSecJointWeights]) + b.first[6] * 4ull;
    return Z_OK;
}

int zr_model_binding(const ZrModel *model, uint32_t binding, uint8_t key_out[16], uint32_t *pairing_out) {
    if (binding >= model->bindings.size())
        return Z_ERROR_RANGE;
    if (key_out)
        std::memcpy(key_out, model->bindings[binding].key, 16);
    if (pairing_out)
        *pairing_out = model->bindings[binding].pairing;
    return Z_OK;
}

ZrTextureSet *zr_texture_set_open(ZrContext *c, ZfsSystem *fs, const uint8_t key[16]) {
    if (!fs || !key)
        return nullptr;
    ZrTextureSet *s = new ZrTextureSet();
    s->context = c;
    if (!open_twin_by_key(fs, key, s->bytes, "texture set")) {
        delete s;
        return nullptr;
    }
    s->fs = fs;
    std::memcpy(s->source_key, key, sizeof(s->source_key));
    ZrTextureSet *out = finish_texture_set(s);
    if (out)
        note_resident_set(out);
    return out;
}

ZrTextureSet *zr_texture_set_open_path(ZrContext *c, ZfsSystem *fs, const char *game_path) {
    uint8_t key[16];
    if (!fs || !game_path || !twin_key_of_path(fs, game_path, key))
        return nullptr;
    ZrTextureSet *set = zr_texture_set_open(c, fs, key);
    if (set)
        set->path = game_path;
    return set;
}

void zr_texture_set_set_path(ZrTextureSet *set, const char *game_path) {
    if (set)
        set->path = game_path ? game_path : "";
}

const char *zr_texture_set_path(const ZrTextureSet *set) {
    return set ? set->path.c_str() : "";
}

ZrTextureSet *zr_texture_set_open_memory(ZrContext *c, const void *twin, size_t size) {
    if (!twin)
        return nullptr;
    ZrTextureSet *s = new ZrTextureSet();
    s->context = c;
    s->bytes.copy(twin, size);
    return finish_texture_set(s);
}

void zr_texture_set_close(ZrTextureSet *set) {
    if (!set)
        return;
    drop_resident_set(set);
    for (ZrTextureSet::Image &image : set->images)
        zr_image_destroy(image.image);
    set->bytes.release();
    delete set;
}

void zr_texture_set_key(const ZrTextureSet *set, uint8_t key_out[16]) {
    std::memcpy(key_out, set->key, 16);
}

uint32_t zr_texture_set_image_count(const ZrTextureSet *set) {
    return static_cast<uint32_t>(set->images.size());
}

ZrImage *zr_texture_set_image(ZrTextureSet *set, uint32_t index) {
    if (index >= set->images.size())
        return nullptr;
    ZrTextureSet::Image &image = set->images[index];
    if (!image.image && set->context) {
        if (!set->bytes.data) {
            if (!set->fs || !open_twin_by_key(set->fs, set->source_key, set->bytes, "texture set"))
                return nullptr;
            note_resident_set(set);
        } else {
            touch_resident_set(set);
        }
        image.image = image.levels > 0 ? zr_image_create_levels(set->context, static_cast<int>(image.width),
                                                                 static_cast<int>(image.height),
                                                                 static_cast<int>(image.levels) + 1)
                                       : zr_image_create(set->context, static_cast<int>(image.width),
                                                         static_cast<int>(image.height));
        if (image.image) {
            /* Where the picture comes from: the set's game path, the image's index and its window. */
            char window[160];
            std::snprintf(window, sizeof(window), "base 0x%X width %u format 0x%02X x %u y %u palette 0x%X",
                          image.base_block, image.buffer_width, image.pixel_format, image.x, image.y,
                          image.palette_block);
            const ZrTwinImage twin = {set->path.empty() ? nullptr : set->path.c_str(), static_cast<int>(index), window};
            zr_image_update_twin(image.image, set->bytes.data + image.offset, &twin);
            set->made++;
            release_made_set(set);
        }
    }
    return image.image;
}

int zr_model_bind(ZrModel *model, ZrTextureSet *set) {
    if (!model || !set)
        return Z_ERROR_INVALID_ARGUMENT;
    return bound_set(model, set)->missing;
}

/* ---- Scene ---- */

void zr_draw_item_default(ZrDrawItem *item, ZrModel *model, ZrTextureSet *set, uint32_t block) {
    *item = ZrDrawItem{};
    item->model = model;
    item->texture_set = set;
    item->block = static_cast<uint16_t>(block);
    item->key = block;
    zr_state_default(&item->state);
    item->transparency = 1.0f;
    for (int k = 0; k < 4; k++)
        item->material_color[k] = item->multiply_color[k] = 1.0f;
    item->family = ZR_FAMILY_PLAIN;
    if (model && block < model->blocks.size()) {
        const ZrModelBlockInfo &info = model->blocks[block].info;
        item->family = static_cast<uint16_t>(info.family);
        item->variant = static_cast<uint16_t>(info.variant);
        std::memcpy(item->multiply_color, info.multiply_color, sizeof(item->multiply_color));
        item->uv_scroll[0] = info.uv_scroll[0];
        item->uv_scroll[1] = info.uv_scroll[1];
    }
}

namespace {

/* The cameras of the views of the frame being built and of the frame before it, for
 * zr_scene_view_continues. Frames are built by one thread at a time. */
struct CameraHistory {
    std::mutex mutex;
    ZrContext *context = nullptr;
    uint64_t frame = 0; /* frames submitted when the cameras of current were noted */
    std::vector<ZrViewCamera> previous, current;
};
CameraHistory camera_history;

/* A camera that turns farther than this in one frame cut, whatever the caller said: the cosine
 * of 60 degrees between the directions it looks along. */
const float kCutTurnCosine = 0.5f;
/* A field of view that changes by this factor or more in one frame cut. */
const float kCutZoom = 1.25f;

/* Whether a camera follows on from the same camera in the frame before: false for a camera
 * the frame before did not have, for a cut the caller counted, and for a turn, a move or a zoom
 * too large for one frame. detected tells the last case. */
bool camera_continues(const ZrViewCamera &before, const ZrViewCamera &now, bool *detected) {
    *detected = false;
    if (before.cut != now.cut)
        return false;
    /* The direction the camera looks along in the world is the view's third column, negated. */
    const float a[3] = {before.view[2], before.view[6], before.view[10]};
    const float b[3] = {now.view[2], now.view[6], now.view[10]};
    const float la = a[0] * a[0] + a[1] * a[1] + a[2] * a[2], lb = b[0] * b[0] + b[1] * b[1] + b[2] * b[2];
    const float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    bool cut = la > 0.0f && lb > 0.0f && dot < kCutTurnCosine * std::sqrt(la * lb);
    if (now.jump_distance > 0.0f) {
        const float dx = now.position[0] - before.position[0], dy = now.position[1] - before.position[1],
                    dz = now.position[2] - before.position[2];
        cut = cut || dx * dx + dy * dy + dz * dz >= now.jump_distance * now.jump_distance;
    }
    if ((before.flags & now.flags & ZR_VIEW_CAMERA_VALID) && before.tan_half_fov > 0.0f && now.tan_half_fov > 0.0f) {
        const float zoom = now.tan_half_fov / before.tan_half_fov;
        cut = cut || zoom >= kCutZoom || zoom * kCutZoom <= 1.0f;
    }
    *detected = cut;
    return !cut;
}

} // namespace

/* The depth record of a view with a camera (ZrSceneViewDepth). False for a view without one. */
static bool view_depth_of(const ZrViewParams &view, ZrSceneViewDepth *out) {
    const ZrViewCamera &camera = view.camera;
    if (!(camera.flags & ZR_VIEW_CAMERA_VALID) || !(camera.guard > 0.0f))
        return false;
    *out = ZrSceneViewDepth{};
    out->camera = camera;
    /* The visible window: the clip volume's x and y within 1 / guard, through the screen scale
     * and offset, less the drawing origin. */
    /* The picture lies centred in the drawing space of 4096 units, so its width follows from
     * the drawing coordinate of its left edge: ZR_GAME_WIDTH for the original's 1792. */
    const float picture_width = std::max(static_cast<float>(ZR_GAME_WIDTH), 2.0f * (2048.0f - view.draw_origin[0]));
    float box[4] = {0.0f, 0.0f, picture_width, static_cast<float>(ZR_GAME_HEIGHT)};
    for (int axis = 0; axis < 2; axis++) {
        const float half = std::fabs(view.screen_scale[axis]) / zr_view_guard(&camera, axis);
        const float centre = view.screen_offset[axis] - view.draw_origin[axis];
        box[axis] = std::max(box[axis], centre - half);
        box[axis + 2] = std::min(box[axis + 2], centre + half);
    }
    if (view.scissor[2] > 0 && view.scissor[3] > 0) {
        box[0] = std::max(box[0], static_cast<float>(view.scissor[0]));
        box[1] = std::max(box[1], static_cast<float>(view.scissor[1]));
        box[2] = std::min(box[2], static_cast<float>(view.scissor[0] + view.scissor[2]));
        box[3] = std::min(box[3], static_cast<float>(view.scissor[1] + view.scissor[3]));
    }
    const int x0 = static_cast<int>(std::floor(box[0])), y0 = static_cast<int>(std::floor(box[1]));
    out->region[0] = static_cast<int16_t>(x0);
    out->region[1] = static_cast<int16_t>(y0);
    out->region[2] = static_cast<int16_t>(std::max(0, static_cast<int>(std::ceil(box[2])) - x0));
    out->region[3] = static_cast<int16_t>(std::max(0, static_cast<int>(std::ceil(box[3])) - y0));
    ZrViewDepthMapping mapping;
    zr_views_depth_mapping(view.clip_matrix, view.screen_scale[2], view.screen_offset[2], &mapping);
    out->raw_near = mapping.raw_near;
    out->raw_far = mapping.raw_far;
    out->perspective = mapping.linear ? 1 : 0;
    out->k = mapping.k;
    out->c = mapping.c;
    return true;
}

void zr_scene_begin_view(ZrFrame *f, const ZrViewParams *view) {
    Scene *scene = scene_of(f);
    ZrSceneViewDepth depth;
    if (view_depth_of(*view, &depth)) {
        bool known = false;
        for (const ZrSceneViewDepth &d : scene->view_depths)
            known = known || std::memcmp(&d, &depth, sizeof(depth)) == 0;
        if (!known)
            scene->view_depths.push_back(depth);
    }
    scene->view = *view;
    scene->view_open = true;
    scene->card_view = -1;
    scene->stats.views++;
    scene->view_continues = false;
    if (scene->want_motion)
        zr_history::begin_view(zr_frame_context(f), zr_context_submitted(zr_frame_context(f)), *view);
    if (zr_step_scan::on()) {
        zr_step_scan::frame(zr_context_submitted(zr_frame_context(f)));
        if (view->camera.id != 0)
            zr_step_scan::camera(view->camera.id, view->camera.view, view->camera.position, view->camera.tan_half_fov);
    }
    if (view->camera.id != 0) {
        ZrContext *context = zr_frame_context(f);
        const uint64_t frame = zr_context_submitted(context);
        std::lock_guard<std::mutex> lock(camera_history.mutex);
        CameraHistory &h = camera_history;
        if (h.context != context || h.frame != frame) {
            /* A new frame: the cameras of the frame before are those to follow on from, unless
             * frames without a camera came between. */
            if (h.context == context && h.frame + 1 == frame)
                h.previous.swap(h.current);
            else
                h.previous.clear();
            h.current.clear();
            h.context = context;
            h.frame = frame;
        }
        const ZrViewCamera *before = nullptr;
        for (const ZrViewCamera &c : h.previous)
            if (c.id == view->camera.id) {
                before = &c;
                break;
            }
        bool detected = false;
        scene->view_continues = before && camera_continues(*before, view->camera, &detected);
        if (!scene->view_continues) {
            scene->stats.camera_cuts++;
            if (detected)
                scene->stats.camera_cuts_detected++;
        }
        bool noted = false;
        for (const ZrViewCamera &c : h.current)
            noted = noted || c.id == view->camera.id;
        if (!noted)
            h.current.push_back(view->camera);
    }
    zr_frame_note_view(f, view);
}

int zr_scene_view_continues(ZrFrame *f) {
    Scene *scene = static_cast<Scene *>(zr_frame_scene_slot(f));
    return scene && scene->view_open && scene->view_continues ? 1 : 0;
}

void zr_scene_frame_records(ZrFrame *f, std::vector<ZrSceneItemRecord> &out) {
    Scene *scene = static_cast<Scene *>(zr_frame_scene_slot(f));
    if (scene)
        out = scene->records;
    else
        out.clear();
}

void zr_scene_draw(ZrFrame *f, const ZrDrawItem *items, int count) {
    /* The stage's results are defined in the console's float mode (rounding toward zero, tiny
     * values flushed). Every other mode gives other vertices, so a caller outside it is a
     * defect of the caller. One read of the control register per call, none per vertex. */
    ZDBG_ASSERT(zrt_float_mode_active());
    Scene *scene = scene_of(f);
    if (!scene->view_open) {
        if (first_report(kReportNoView, 0))
            zlog_write(log_channel(), ZLOG_ERROR, "zr_scene_draw outside a view: the items are not drawn");
        return;
    }
    auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < count; i++)
        draw_item(f, *scene, items[i]);
    if (scene->card_mode != ZR_VERTEX_STAGE_PRECISE) {
        zr_vstage::Context *vc = zr_frame_vstage_context(zr_frame_context(f));
        scene->stats.card_array_bytes = zr_vstage::arena_live_words(vc) * 4;
        if (const zr_vstage::Frame *cf = zr_frame_vstage(f))
            scene->stats.card_param_bytes =
                (zr_vstage::kHeaderWords + zr_vstage::kFogWords + zr_vstage::kNormalTableWords + cf->views.size() +
                 cf->lights.size() + cf->materials.size() + cf->items.size() + cf->item_extras.size() +
                 cf->runs.size() + cf->groups.size() + cf->bone_lists.size() + cf->bones.size()) *
                4ull;
    }
    scene->stats.cpu_microseconds += static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
}

void zr_scene_end_view(ZrFrame *f) {
    scene_of(f)->view_open = false;
    /* Release uncompressed twin bytes of texture sets once all images are materialized, or after
     * an idle window without new image realizations on partially-made sets; any image or mipmap
     * requested on a later frame re-opens its twin from fs on demand. */
    ZrContext *ctx = zr_frame_context(f);
    const uint64_t frame = ctx ? zr_context_submitted(ctx) : 0;
    std::lock_guard<std::mutex> lock(resident_sets_mutex);
    for (auto it = resident_sets.begin(); it != resident_sets.end();) {
        ZrTextureSet *set = *it;
        const bool all_made = set->made >= set->images.size();
        const bool idle_partial = set->made > 0 && frame >= set->last_use_frame &&
                                  (frame - set->last_use_frame) >= kResidentSetIdleFrames;
        if (set->context == ctx && (all_made || idle_partial)) {
            set->bytes.release();
            it = resident_sets.erase(it);
        } else {
            ++it;
        }
    }
}

void zr_scene_stats(ZrFrame *f, ZrSceneStats *out) {
    *out = scene_of(f)->stats;
}

void zr_scene_note_culled(ZrFrame *f, uint32_t models, uint32_t blocks) {
    if (!f || (models == 0 && blocks == 0))
        return;
    ZrSceneStats &stats = scene_of(f)->stats;
    stats.models_culled_by_caller += models;
    stats.blocks_culled_by_caller += blocks;
}

uint32_t zr_scene_add_light_set(ZrFrame *f, const ZrSceneLightSet *set) {
    std::vector<ZrSceneLightSet> &sets = scene_of(f)->light_sets;
    for (size_t i = 0; i < sets.size(); i++)
        if (std::memcmp(&sets[i], set, sizeof(*set)) == 0)
            return static_cast<uint32_t>(i + 1);
    if (sets.size() >= ZR_SCENE_LIGHT_SET_LIMIT)
        return 0;
    sets.push_back(*set);
    return static_cast<uint32_t>(sets.size());
}

int zr_scene_sphere_in_view(const ZrViewCamera *camera, const float sphere[4]) {
    if (!(camera->flags & ZR_VIEW_CAMERA_VALID))
        return 1;
    const float *v = camera->view;
    float c[3];
    for (int j = 0; j < 3; j++)
        c[j] = sphere[0] * v[j] + sphere[1] * v[4 + j] + sphere[2] * v[8 + j] + v[12 + j];
    const float r = sphere[3];
    const float tx = camera->tan_half_fov * camera->aspect, ty = camera->tan_half_fov;
    /* Outward distances to the six planes: the four sides through the camera, then near and far. */
    const float sx = 1.0f / std::sqrt(1.0f + tx * tx), sy = 1.0f / std::sqrt(1.0f + ty * ty);
    const float d[6] = {(c[0] + tx * c[2]) * sx,  (-c[0] + tx * c[2]) * sx, (c[1] + ty * c[2]) * sy,
                        (-c[1] + ty * c[2]) * sy, c[2] + camera->near_z,    -c[2] - camera->far_z};
    for (float distance : d)
        if (!(distance < r))
            return 0;
    return 1;
}

int zr_scene_cull_block(ZrFrame *f, const ZrViewCamera *camera, const ZrCullBlock *block) {
    int drawn;
    ZrSceneStats *stats = f ? &scene_of(f)->stats : nullptr;
    const uint32_t reasons = block->caller & ZR_CULL_REASONS;
    if (camera->flags & ZR_VIEW_CAMERA_DRAW_ALL) {
        drawn = 1;
    } else if (camera->flags & ZR_VIEW_CAMERA_CALLER_CULLS) {
        drawn = reasons == 0;
        if (stats && (camera->flags & ZR_VIEW_CAMERA_VALID)) {
            const int tested = zr_scene_sphere_in_view(camera, block->sphere);
            if (!drawn && tested)
                stats->cull_kept_by_test[std::countr_zero(reasons)]++;
            else if (drawn && !tested) {
                if (block->caller & ZR_CULL_TESTED)
                    stats->cull_left_by_test_tested++;
                else
                    stats->cull_left_by_test_untested++;
            }
        }
    } else {
        drawn = zr_scene_sphere_in_view(camera, block->sphere);
    }
    if (stats) {
        stats->blocks_given++;
        if (!drawn)
            stats->blocks_hidden++;
    }
    return drawn;
}

void zr_scene_note_depth_write_after_scene(ZrFrame *f) {
    if (Scene *scene = static_cast<Scene *>(zr_frame_scene_slot(f)))
        scene->stats.depth_writes_after_scene++;
}

/* ---- Inspector ---- */

int zr_scene_last_items(ZrSceneItemRecord *out, int capacity) {
    std::lock_guard<std::mutex> lock(last_frame.mutex);
    int count = static_cast<int>(last_frame.records.size());
    for (int i = 0; out && i < count && i < capacity; i++)
        out[i] = last_frame.records[static_cast<size_t>(i)];
    return count;
}

int zr_scene_last_views(ZrSceneViewDepth *out, int capacity) {
    std::lock_guard<std::mutex> lock(last_frame.mutex);
    const int count = static_cast<int>(last_frame.views.size());
    for (int i = 0; out && i < count && i < capacity; i++)
        out[i] = last_frame.views[static_cast<size_t>(i)];
    return count;
}

int zr_scene_last_light_sets(ZrSceneLightSet *out, int capacity) {
    std::lock_guard<std::mutex> lock(last_frame.mutex);
    const int count = static_cast<int>(last_frame.light_sets.size());
    for (int i = 0; out && i < count && i < capacity; i++)
        out[i] = last_frame.light_sets[static_cast<size_t>(i)];
    return count;
}

void zr_scene_last_stats(ZrSceneStats *out) {
    std::lock_guard<std::mutex> lock(last_frame.mutex);
    *out = last_frame.stats;
}

void zr_scene_set_debug_stats(int enabled) {
    g_scene_debug_stats.store(enabled < 0 ? -1 : (enabled ? 1 : 0), std::memory_order_relaxed);
}

int zr_scene_debug_stats(void) {
    const int mode = g_scene_debug_stats.load(std::memory_order_relaxed);
    if (mode >= 0)
        return mode;
    return zr_gpu_pass_timing_state() != 0 ? 1 : 0;
}

void zr_scene_settle(ZrContext *c) {
    if (!c)
        return;
    zr_context_finish(c);
    if (zr_vstage::Context *vc = zr_frame_vstage_context(c))
        publish_ready(vc, true);
}

const float *zr_scene_normal_table() {
    return normal_table();
}

void zr_scene_inspector_panel(void *) {
    static std::vector<ZrSceneItemRecord> records;
    static char filter[64];
    ZrSceneStats stats;
    {
        std::lock_guard<std::mutex> lock(last_frame.mutex);
        records = last_frame.records;
        stats = last_frame.stats;
    }
    static const char *const kVariants[] = {"vertex color", "light", "specular", "specular, 2 strips", "reflection"};
    static const char *const kSides[] = {"both", "front", "back"};
    static const char *const kBlends[ZR_BLEND_COUNT] = {
        "none",         "normal",           "add",        "subtract", "fixed", "fixed add", "fixed subtract", "darken",
        "darken fixed", "darken fixed add", "difference", "keep",     "zero",  "dest alpha", "by dest alpha", "add by dest alpha", "subtract by dest alpha",
        "source by alpha"};
    const ImVec4 kGood(0.42f, 0.80f, 0.42f, 1.0f), kWarning(0.92f, 0.78f, 0.30f, 1.0f),
        kError(0.92f, 0.38f, 0.36f, 1.0f);
    ZrGpuStats gpu;
    zr_gpu_last_stats(&gpu);
    /* A tooltip for the item drawn last. */
    auto tip = [](const char *text) {
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
            ImGui::TextUnformatted(text);
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    };

    /* The summary in sentences: what was drawn, where its vertices were computed, and whether
     * anything went wrong. */
    const uint32_t drawn = stats.items - stats.items_skipped;
    const uint32_t on_card = stats.items_by_stage[ZR_ITEM_STAGE_CARD];
    const uint32_t no_room = stats.items_by_stage[ZR_ITEM_STAGE_ROOM];
    const uint32_t by_design = stats.items_by_stage[ZR_ITEM_STAGE_WIDE] + stats.items_by_stage[ZR_ITEM_STAGE_JOINTS];
    ImGui::Text("%u models drawn in %u views, %u triangles of %u reach the picture.", drawn, stats.views,
                stats.triangles_out, stats.triangles_in);
    tip("The items of the last frame's 3D scene: one block of one model each. A triangle does not reach the "
                 "picture when it lies outside the view or faces away.");
    ImGui::Text("The game's view rule left out %u models and %u blocks (%u culled by frustum). The views drew %u of the "
                "%u blocks given to them. %u 2D draws wrote depth after the scene.",
                stats.models_culled_by_caller, stats.blocks_culled_by_caller, stats.items_culled,
                stats.blocks_given - stats.blocks_hidden, stats.blocks_given, stats.depth_writes_after_scene);
    tip("Models and blocks that lay outside the game's own view by the game's rule. They still reach the scene "
        "renderer, which draws them only in the views of other cameras. The 2D draws count those into the game "
        "picture that write depth after its first scene draw, so that the depth at the end of the frame is not the "
        "scene's alone.");
    ImGui::Text("%u of the views' cameras did not follow on from the frame before (%u found by the renderer's own "
                "check).",
                stats.camera_cuts, stats.camera_cuts_detected);
    tip("A camera cuts when the game says so (a jump, a switch of cameras, a new place or battle) or when it "
        "turned, moved or zoomed too far for one frame. What a renderer keeps from frame to frame is only valid "
        "while a camera does not cut.");
    if (drawn == 0)
        ImGui::TextDisabled("No 3D scene in the last frame (a menu, a movie or a load).");
    else if (on_card == drawn)
        ImGui::TextColored(kGood, "All of them computed on the graphics card, nothing refused.");
    else if (no_room > 0)
        ImGui::TextColored(kWarning, "%u on the graphics card, %u kept on the processor for want of room on the card.",
                           on_card, no_room);
    else
        ImGui::Text("%u on the graphics card, %u on the processor (%u of them by design).", on_card, drawn - on_card,
                    by_design);
    tip("Where the models' vertices are placed and lit (the setting video.vertex_stage). Wide normals, "
                 "more joints than the card's matrices and the light program of six lights stay on the processor by design. Want of room means the card's "
                 "model arrays were full: worth a report.");
    if (gpu.upload_rate_mib_s < ZR_GPU_SLOW_UPLOAD_MIB_S)
        ImGui::TextColored(kError, "Uploads to the graphics card: slow, %u MiB/s at the start (upload memory in mapped "
                                   "video memory). Restart the program.",
                           gpu.upload_rate_mib_s);
    else
        ImGui::TextColored(kGood, "Uploads to the graphics card: normal, %u MiB/s at the start.",
                           gpu.upload_rate_mib_s);
    tip("Measured once when the graphics device was made. Below 512 MiB/s every frame crawls.");
    if (ImGui::CollapsingHeader("Details")) {
        ImGui::Text("%u views, %u items (%u skipped, %u culled), %u strips, %u vertices (%u skinned, %u blended)",
                    stats.views, stats.items, stats.items_skipped, stats.items_culled, stats.runs, stats.vertices_in,
                    stats.vertices_skinned, stats.vertices_blended);
        ImGui::Text("triangles: %u in, %u drawn, %u outside the clip volume, %u by the face test", stats.triangles_in,
                    stats.triangles_out, stats.triangles_rejected, stats.triangles_culled);
        ImGui::Text("%u draws, %u highlight strips, %u reflection strips (%u of them in their run's draw), %u strips "
                    "without their image, stage %.3f ms",
                    stats.draws, stats.highlight_strips, stats.reflection_strips, stats.second_layers, stats.untextured_runs,
                    static_cast<double>(stats.cpu_microseconds) / 1000.0);
        ImGui::Text("on the graphics card: %u vertices in %u strips of %u items (%u triangles), %u blocks sent and %u "
                    "kept here this frame, arrays %.1f MiB, parameters %.1f KiB",
                    stats.vertices_card, stats.runs_card, stats.items_card, stats.triangles_card, stats.blocks_on_card,
                    stats.blocks_refused, static_cast<double>(stats.card_array_bytes) / (1024.0 * 1024.0),
                    static_cast<double>(stats.card_param_bytes) / 1024.0);
        ImGui::Text("items by stage: %u processor, %u card; kept on the processor: %u wide normals, %u joints beyond "
                    "the matrices, %u no room",
                    stats.items_by_stage[ZR_ITEM_STAGE_PROCESSOR], stats.items_by_stage[ZR_ITEM_STAGE_CARD],
                    stats.items_by_stage[ZR_ITEM_STAGE_WIDE], stats.items_by_stage[ZR_ITEM_STAGE_JOINTS], no_room);
        ImGui::Text("device: %u draws of %u given, %u passes, %u pipeline, %u bind group and %u scissor changes, "
                    "%u parameter blocks",
                    gpu.draws, gpu.draws_recorded, gpu.passes, gpu.pipeline_sets, gpu.bind_group_sets, gpu.scissor_sets,
                    gpu.uniform_blocks);
        ImGui::Text("uploaded: %.1f KiB of vertices, %.1f KiB of indices, %.1f KiB of parameters; %u textures of "
                    "%.1f MiB, buffers of %.1f MiB",
                    static_cast<double>(gpu.vertex_bytes) / 1024.0, static_cast<double>(gpu.index_bytes) / 1024.0,
                    static_cast<double>(gpu.uniform_bytes) / 1024.0, gpu.textures,
                    static_cast<double>(gpu.texture_bytes) / (1024.0 * 1024.0),
                    static_cast<double>(gpu.buffer_bytes) / (1024.0 * 1024.0));
    }
    ImGui::Separator();
    ImGui::SetNextItemWidth(240.0f);
    ImGui::InputTextWithHint("##filter", "model or block name", filter, sizeof(filter));
    tip("Shows only the items whose model or block name holds this text.");
    std::vector<int> shown;
    for (int i = 0; i < static_cast<int>(records.size()); i++) {
        const ZrSceneItemRecord &r = records[static_cast<size_t>(i)];
        if (!filter[0] || std::strstr(r.model_name, filter) || std::strstr(r.block_name, filter))
            shown.push_back(i);
    }
    ImGui::SameLine();
    ImGui::Text("%zu of %zu items", shown.size(), records.size());
    if (!ImGui::BeginTable("items", 12,
                           ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                               ImGuiTableFlags_SizingFixedFit))
        return;
    static const char *const kColumns[12] = {"#",      "pass",  "model",    "block",   "family", "variant",
                                             "joints", "sides", "vertices", "texture", "blend",  "stage"};
    static const char *const kColumnHelp[12] = {
        "The item's place in the frame's list.",
        "The drawing pass: the scene is drawn in passes, opaque items before see-through ones.",
        "The model file the item comes from.",
        "The block of the model: its number and its name in the model file.",
        "The original's rendering family of the block: PLAIN for maps and objects, ENV for characters with joints, "
        "ADD and ADD_ENV with point lights, and the special ones.",
        "The vertex program of the family: vertex colours, lighting, a specular highlight (drawn as a second strip) "
        "or a reflection.",
        "How many joint matrices move each vertex: 0 for a rigid block.",
        "The sides drawn: both, or only those facing the view (front) or away from it (back).",
        "The block's vertices and strips, and the triangles that reach the picture of those given.",
        "The image the block is textured with, by its number in the model's texture set.",
        "How the block is mixed with what is behind it.",
        "Where the vertices were computed: on the graphics card, or on the processor, with the reason when the card "
        "was the choice.",
    };
    static const char *const kStages[ZR_ITEM_STAGE_COUNT] = {"processor", "card", "processor: wide normals",
                                                             "processor: joints", "processor: no room"};
    ImGui::TableSetupScrollFreeze(0, 1);
    for (const char *column : kColumns)
        ImGui::TableSetupColumn(column);
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    for (int c = 0; c < 12; c++) {
        ImGui::TableSetColumnIndex(c);
        ImGui::TableHeader(kColumns[c]);
        tip(kColumnHelp[c]);
    }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()));
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++) {
            const int i = shown[static_cast<size_t>(row)];
            const ZrSceneItemRecord &r = records[static_cast<size_t>(i)];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%d", i);
            ImGui::TableNextColumn();
            ImGui::Text("%u", r.pass);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.model_name);
            ImGui::TableNextColumn();
            ImGui::Text("%u %s", r.block, r.block_name);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.drawn ? family_name(r.family) : "(nothing drawn)");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.variant < 5 ? kVariants[r.variant] : "?");
            ImGui::TableNextColumn();
            ImGui::Text("%u", r.joint_mode);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.sides < 3 ? kSides[r.sides] : "?");
            ImGui::TableNextColumn();
            ImGui::Text("%u in %u, %u of %u triangles", r.vertices, r.strips, r.triangles_out, r.triangles_in);
            ImGui::TableNextColumn();
            if (r.image != ZR_IMAGE_NONE)
                ImGui::Text("image %u", r.image);
            else
                ImGui::TextDisabled("none");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.blend < ZR_BLEND_COUNT ? kBlends[r.blend] : "?");
            ImGui::TableNextColumn();
            if (r.stage == ZR_ITEM_STAGE_ROOM)
                ImGui::TextColored(kWarning, "%s", kStages[r.stage]);
            else
                ImGui::TextUnformatted(r.stage < ZR_ITEM_STAGE_COUNT ? kStages[r.stage] : "?");
        }
    }
    ImGui::EndTable();
}

/* ---- Where the vertex stage runs ---- */

namespace {

/* A number generator of the self-test: the same input every time. */
struct TestNumbers {
    uint32_t state = 0x2545F491u;
    uint32_t next() {
        state = state * 1664525u + 1013904223u;
        return state;
    }
    float range(float low, float high) {
        return low + (high - low) * static_cast<float>(next() >> 8) / 16777216.0f;
    }
};

/* The self-test of the card: runs of a small block through the integer passes and through the
 * processor's stage, which must give the same device vertices (those of the second strips too),
 * flags, kept triangles and per item triangle counts. The runs cover every family and program:
 * in PLAIN the vertex color program with byte colors and fog, the light program with normals,
 * float colors and the stored face normals, the light program without normals or colors with the
 * face test from the positions, the highlight with the normalisation, the two strips and the
 * turned reflection; in ENV the joints for two entries with the shape blend of positions and
 * normals, the normalisation, the mirror, one fog value and the highlight, and the joints for one
 * entry with the two strips; in ADD_ENV the joints for up to four entries with the point lights,
 * the blend of colors and the reflection, and the point lights with the normals of the table; in
 * ADD the vertex color program with the point lights on the table's normals and the map blend,
 * the highlight with the point lights before the normalisation, the front face highlight, two
 * strips and turned reflection, the two strips and the reflection of the other sides; in PROREAL
 * the projector with the hard step on joints and normals and on the table's normals; in TEX_ENV
 * the silhouette without the clip test and its flat color; in DROP the flat color with the
 * joints; in the six-light program the routines by material: the highlight, the highlight strip
 * with the fade factor and the environment strip; the drop by two planes; the coordinates of
 * a copy of the picture on joints with normals; and the point highlight of the vertex colour
 * program. Vertices fall inside
 * and outside the clip volume. In the stage's float mode, with the render thread idle. */
bool card_self_test(ZrContext *c, zr_vstage::Context *vc) {
    using namespace zr_vstage;
    std::fenv_t saved;
    std::fegetenv(&saved);
    zrt_float_mode_enter();
    const uint32_t kRuns = 43;
    uint32_t run_start[kRuns], run_count[kRuns];
    uint32_t vertices_total = 0;
    for (uint32_t r = 0; r < kRuns; r++) {
        run_start[r] = vertices_total;
        run_count[r] = 26 + (r * 7) % 15;
        vertices_total += run_count[r];
    }
    const uint32_t kVertices = vertices_total;
    TestNumbers numbers;
    std::vector<float> positions(kVertices * 4), tex_t(kVertices), normals(kVertices * 3), colors(kVertices * 4),
        face_normals(kVertices * 3), weights(kVertices * 4), color_targets(kVertices * 8),
        shape_targets(kVertices * 16), emboss_vectors(kVertices * 9);
    std::vector<uint8_t> bytes(kVertices * 4), joints(kVertices * 4), normal_indices(kVertices);
    for (uint32_t i = 0; i < kVertices; i++) {
        /* Most inside the clip volume, some outside, a few behind the eye (the silhouette keeps
         * those whose w is not 0). */
        const float reach = (i % 7) == 3 ? 3.0f : 1.0f;
        positions[i * 4 + 0] = numbers.range(-300.0f, 300.0f) * reach;
        positions[i * 4 + 1] = numbers.range(-250.0f, 250.0f) * reach;
        positions[i * 4 + 2] = (i % 13) == 6 ? numbers.range(-2000.0f, -900.0f) : numbers.range(-300.0f, 300.0f) * reach;
        positions[i * 4 + 3] = numbers.range(-1.0f, 4.0f);
        tex_t[i] = numbers.range(-1.0f, 4.0f);
        for (int k = 0; k < 3; k++) {
            normals[i * 3 + k] = numbers.range(-1.0f, 1.0f);
            face_normals[i * 3 + k] = numbers.range(-1.0f, 1.0f);
        }
        /* Indices of the table, and some beyond it. */
        normal_indices[i] = static_cast<uint8_t>((numbers.next() >> 24) % 120);
        for (int k = 0; k < 4; k++) {
            colors[i * 4 + k] = numbers.range(0.0f, 255.0f);
            bytes[i * 4 + k] = static_cast<uint8_t>(numbers.next() >> 24);
            /* Joints 0 to 3, with an unused entry now and then. */
            const uint32_t pick = numbers.next() >> 28;
            joints[i * 4 + k] = pick >= 13 ? 0xFF : static_cast<uint8_t>(pick & 3);
            weights[i * 4 + k] = numbers.range(0.0f, 0.6f);
        }
        for (int k = 0; k < 8; k++)
            color_targets[i * 8 + k] = numbers.range(0.0f, 255.0f);
        for (int k = 0; k < 9; k++)
            emboss_vectors[i * 9 + k] = numbers.range(-2.0f, 2.0f);
        for (int k = 0; k < 16; k++)
            shape_targets[i * 16 + k] =
                (k / 4) % 2 == 0 && (k / 4) < 2 ? numbers.range(-300.0f, 300.0f) : numbers.range(-1.0f, 1.0f);
    }
    /* Four joints: turns about y and z with a translation. */
    float bones[4 * 16];
    for (int b = 0; b < 4; b++) {
        float *m = bones + b * 16;
        std::memset(m, 0, 16 * sizeof(float));
        const float a = numbers.range(-1.5f, 1.5f), cs = std::cos(a), sn = std::sin(a);
        m[0] = cs;
        m[2] = -sn;
        m[5] = 1.0f;
        m[8] = sn;
        m[10] = cs;
        m[12] = numbers.range(-40.0f, 40.0f);
        m[13] = numbers.range(-40.0f, 40.0f);
        m[14] = numbers.range(-40.0f, 40.0f);
        m[15] = 1.0f;
    }
    ZrViewParams view = {};
    const float clip[16] = {1.2f, 0.01f, 0.0f, 0.0f, 0.02f, 1.6f, 0.0f, 0.0f,
                            0.0f, 0.0f,  1.001f, 1.0f, 3.0f, -5.0f, -2.0f, 800.0f};
    std::memcpy(view.clip_matrix, clip, sizeof(clip));
    const float scale[4] = {256.0f, -224.0f, -8388600.0f, 0.0f}, offset[4] = {2048.0f, 2048.0f, 8388600.0f, 0.0f};
    std::memcpy(view.screen_scale, scale, sizeof(scale));
    std::memcpy(view.screen_offset, offset, sizeof(offset));
    view.draw_origin[0] = 1792.0f;
    view.draw_origin[1] = 1824.0f;
    const float fog[4] = {20.0f, 230.0f, -30.0f, 90000.0f};
    std::memcpy(view.fog_params, fog, sizeof(fog));
    ZrLightParams lights = {};
    for (int k = 0; k < 3; k++) {
        for (int j = 0; j < 3; j++) {
            lights.direction[k][j] = numbers.range(-1.0f, 1.0f);
            lights.color[k][j] = numbers.range(0.0f, 1.2f);
            lights.point_position[k][j] = numbers.range(-200.0f, 200.0f);
            lights.point_color[k][j] = numbers.range(0.0f, 3000.0f);
        }
    }
    lights.point_count = 2;
    const float ambient[4] = {0.2f, 0.3f, 0.25f, 1.0f}, camera[4] = {10.0f, 50.0f, -300.0f, 1.0f};
    std::memcpy(lights.ambient, ambient, sizeof(ambient));
    std::memcpy(lights.camera, camera, sizeof(camera));
    /* The six lights and the split ambient, twice: the second set is that of a run's material. */
    ZrLightParams six[2];
    for (ZrLightParams &l : six) {
        l = lights;
        l.program = ZR_LIGHT_PROGRAM_SIX_SPLIT;
        for (int k = 0; k < 3; k++) {
            for (int j = 0; j < 3; j++) {
                l.direction[k][j] = numbers.range(-1.0f, 1.0f);
                l.direction_more[k][j] = numbers.range(-1.0f, 1.0f);
                l.color_more[k][j] = numbers.range(0.0f, 1.2f);
            }
            l.ambient_lower[k] = numbers.range(0.0f, 0.6f);
            l.split_axis[k] = numbers.range(-0.6f, 0.6f);
        }
    }
    six[1].point_count = 3;
    /* The field program: the console's fade with its defect, and corrected. A run of the field
     * program in an item of the six-light program. The point lights weighed by distance alone. */
    ZrLightParams field[2] = {six[0], six[1]}, field_run = six[1], by_distance = lights;
    field[0].program = field[1].program = field_run.program = ZR_LIGHT_PROGRAM_FIELD;
    field[1].flags = ZR_LIGHT_FIX_FADE_PLANE;
    by_distance.flags = ZR_LIGHT_POINTS_BY_DISTANCE;
    by_distance.point_count = 3;
    /* The fade of the alpha by a plane: from a start, over a length. */
    const float fade[7] = {0.6f, -0.48f, 0.64f, 20.0f, -60.0f, 150.0f, 1.0f / 150.0f};
    float rotation[12];
    for (float &value : rotation)
        value = numbers.range(-1.0f, 1.0f);
    const float window[4] = {0.125f, 0.5f, 0.25f, 0.75f};
    float projector[16];
    for (float &value : projector)
        value = numbers.range(-0.01f, 0.01f);
    projector[12] = 0.5f;
    projector[13] = 0.25f;
    const float projection_window[4] = {0.0625f, 0.75f, 0.125f, 0.5f};
    /* A world matrix (a turn about y, a scale and a move) and two planes that cut through the runs. */
    const float world[12] = {0.8f, 0.0f, -0.6f, 0.0f, 1.1f, 0.0f, 0.6f, 0.0f, 0.8f, 15.0f, -30.0f, 40.0f};
    const float planes[8] = {0.6f, 0.0f, 0.8f, -40.0f, -0.28f, 0.96f, 0.0f, -120.0f};

    /* The arrays in the arena as card_block lays them out, and a block record per run. */
    const uint64_t index_words = (kVertices + 3) / 4;
    const uint64_t words = kRuns * kBlockWords + kVertices * (4 + 1 + 3 + 4 + 1 + 3 + 1 + 4 + 8 + 16 + 9) + index_words;
    uint64_t base = 0;
    if (!arena_alloc(vc, words, &base, zr_context_submitted(c))) {
        std::fesetenv(&saved);
        return false;
    }
    Frame frame;
    frame.uploads.emplace_back();
    Upload &u = frame.uploads.back();
    u.offset = base;
    u.words.assign(words, 0);
    uint64_t cursor = kRuns * kBlockWords;
    auto put = [&](const void *from, uint64_t count) {
        const uint32_t at = static_cast<uint32_t>(base + cursor);
        std::memcpy(u.words.data() + cursor, from, count * 4);
        cursor += count;
        return at;
    };
    CardBlock all;
    all.positions = put(positions.data(), kVertices * 4);
    all.tex_t = put(tex_t.data(), kVertices);
    const uint32_t normals_at = put(normals.data(), kVertices * 3);
    const uint32_t colors_at = put(colors.data(), kVertices * 4);
    const uint32_t bytes_at = put(bytes.data(), kVertices);
    const uint32_t faces_at = put(face_normals.data(), kVertices * 3);
    all.joint_indices = put(joints.data(), kVertices);
    all.joint_weights = put(weights.data(), kVertices * 4);
    const uint32_t color_targets_at = put(color_targets.data(), kVertices * 8);
    const uint32_t shape_targets_at = put(shape_targets.data(), kVertices * 16);
    const uint32_t emboss_at = put(emboss_vectors.data(), kVertices * 9);
    const uint32_t indices_at = static_cast<uint32_t>(base + cursor);
    std::memcpy(u.words.data() + cursor, normal_indices.data(), kVertices);
    frame.arena_words = arena_size_words(vc);

    const uint32_t view_index = card_add_view(frame, view);
    std::vector<ZrGpuVertex> expected, expected_second;
    std::vector<uint8_t> second_written; /* the places of expected_second a run's second strip has */
    std::vector<uint8_t> expected_clip;
    std::vector<uint32_t> expected_triangles; /* the kept triangles, by card vertex index */
    std::vector<uint32_t> expected_counts;    /* per run (one item each): kept, outside, by the face test */
    Scene work;
    std::vector<Zr2dVertex> strip, second;
    std::vector<uint32_t> highlight;
    std::vector<uint8_t> clip_flags, skip_flags;
    std::vector<uint16_t> beyond_flags;
    std::vector<uint32_t> triangles;
    for (uint32_t run = 0; run < kRuns; run++) {
        const uint32_t start = run_start[run], n = run_count[run];
        StageInput in = {};
        in.view = &view;
        std::memcpy(in.clip_matrix, clip, sizeof(clip));
        in.positions = positions.data() + start * 4;
        in.tex_t = tex_t.data() + start;
        in.uv_scroll[0] = 0.25f;
        in.uv_scroll[1] = -0.5f;
        in.u_scale = 1.5f;
        in.u_offset = -0.125f;
        in.v_scale = 0.75f;
        in.v_offset = 0.0625f;
        std::memcpy(in.fog_params, fog, sizeof(fog));
        const float multiply[4] = {1.0f, 0.9f, 1.1f, 1.0f}, material[4] = {0.8f, 0.9f, 0.7f, 0.95f};
        std::memcpy(in.multiply_color, multiply, sizeof(multiply));
        std::memcpy(in.material_color, material, sizeof(material));
        in.family = ZR_FAMILY_PLAIN;
        in.alpha_limit = 128.0f;
        for (int k = 0; k < 3; k++) {
            in.specular_color[k] = 0.5f + 0.1f * static_cast<float>(k);
            in.specular[k] = in.specular_color[k] * 0.75f;
        }
        in.squarings = 1 + static_cast<int>(run % 4) * 3;
        std::memcpy(in.reflection_window, window, sizeof(window));
        in.reflection_u_scale = 2.0f;
        in.reflection_u_offset = -0.25f;
        in.reflection_v_scale = 1.0f;
        in.reflection_v_offset = 0.5f;
        in.reflection_color = 0x3C3C3C3Cu;
        CardBlock cb = all;
        CardItem ci;
        RunPrepare rp;
        uint32_t sides = ZR_SIDES_BOTH;
        auto with_normals = [&]() {
            in.normals = normals.data() + start * 3;
            cb.normals = normals_at;
        };
        auto with_float_colors = [&]() {
            in.float_colors = colors.data() + start * 4;
            cb.colors = colors_at;
            cb.color_kind = 1;
        };
        auto with_byte_colors = [&]() {
            in.byte_colors = bytes.data() + start * 4;
            cb.colors = bytes_at;
            cb.color_kind = 2;
        };
        auto with_faces = [&]() {
            in.face_normals = face_normals.data() + start * 3;
            cb.face_normals = faces_at;
        };
        auto with_table = [&]() {
            in.normal_indices = normal_indices.data() + start;
            cb.normal_indices = indices_at * 4;
        };
        auto with_joints = [&](uint32_t mode) {
            rp.skinned = ci.skinned = true;
            rp.joint_indices = joints.data() + start * 4;
            rp.joint_weights = weights.data() + start * 4;
            rp.joint_mode = ci.joint_mode = mode;
            rp.bones = ci.bones = bones;
            rp.bone_count = ci.bone_count = 4;
        };
        auto with_shape = [&](float weight) {
            rp.blend_shape = true;
            rp.targets = shape_targets.data() + start * 16;
            rp.shape_weight = ci.shape_weight = weight;
            ci.blend = 2;
            cb.morph = shape_targets_at;
            cb.morph_quadwords = 4;
        };
        auto with_color_blend = [&](float weight) {
            rp.blend_colors = true;
            rp.targets = color_targets.data() + start * 8;
            rp.shape_weight = ci.shape_weight = weight;
            ci.blend = 1;
            cb.morph = color_targets_at;
            cb.morph_quadwords = 2;
        };
        auto with_emboss = [&](float scale) {
            in.six_program = ZR_MATERIAL_PROGRAM_EMBOSS;
            in.emboss_vectors = emboss_vectors.data() + start * 9;
            in.emboss_scale = scale;
            cb.emboss = emboss_at;
        };
        auto with_projector = [&](bool hard_step) {
            in.projector = projector;
            std::memcpy(in.projection_window, projection_window, sizeof(projection_window));
            in.hard_step = hard_step;
            in.fog_off = true;
        };
        in.lights = &lights;
        in.variant = ZR_VARIANT_LIGHT;
        switch (run) {
        case 0:
            in.lights = nullptr;
            in.variant = ZR_VARIANT_VERTEX_COLOR;
            with_byte_colors();
            break;
        case 1:
            in.fog_off = true;
            with_normals();
            with_float_colors();
            with_faces();
            sides = ZR_SIDES_FRONT;
            break;
        case 2:
            sides = ZR_SIDES_BACK;
            break;
        case 3:
            in.variant = ZR_VARIANT_SPECULAR;
            with_normals();
            with_float_colors();
            in.normalize = true;
            with_faces();
            sides = ZR_SIDES_FRONT;
            break;
        case 4:
            in.variant = ZR_VARIANT_SPECULAR_TWO_STRIPS;
            with_normals();
            with_float_colors();
            sides = ZR_SIDES_BACK;
            break;
        case 5:
            in.variant = ZR_VARIANT_REFLECTION;
            in.fog_off = true;
            with_normals();
            with_float_colors();
            in.reflection_rotation = rotation;
            break;
        case 6:
            in.family = ZR_FAMILY_ENV;
            in.variant = ZR_VARIANT_SPECULAR;
            with_normals();
            with_float_colors();
            with_joints(2);
            with_shape(0.375f);
            in.normalize = true;
            sides = ZR_SIDES_FRONT;
            rp.mirror = ci.mirror = true;
            break;
        case 7:
            in.family = ZR_FAMILY_ADD_ENV;
            in.variant = ZR_VARIANT_REFLECTION;
            in.point_lights = true;
            with_normals();
            with_float_colors();
            with_joints(4);
            with_color_blend(0.8125f);
            break;
        case 8:
            in.family = ZR_FAMILY_ENV;
            in.variant = ZR_VARIANT_SPECULAR_TWO_STRIPS;
            with_normals();
            with_float_colors();
            with_joints(1);
            sides = ZR_SIDES_BACK;
            break;
        case 9:
            /* ADD_ENV without normals: the point lights take the table's. */
            in.family = ZR_FAMILY_ADD_ENV;
            in.point_lights = true;
            with_float_colors();
            with_table();
            with_joints(2);
            break;
        case 10:
            /* The map layout of ADD: byte colors, the point lights on the table, the blend of
             * three color lanes. */
            in.family = ZR_FAMILY_ADD;
            in.variant = ZR_VARIANT_VERTEX_COLOR;
            in.point_lights = true;
            with_byte_colors();
            with_table();
            with_color_blend(0.5625f);
            rp.shape_lanes = ci.lanes = 3;
            break;
        case 11:
            /* The ADD highlight of both sides: the point lights see the normal before it is
             * normalised. */
            in.family = ZR_FAMILY_ADD;
            in.variant = ZR_VARIANT_SPECULAR;
            in.point_lights = true;
            with_normals();
            with_float_colors();
            with_shape(0.25f);
            in.normalize = true;
            rp.raw_point_normals = ci.raw_point_normals = true;
            break;
        case 12:
            in.family = ZR_FAMILY_ADD;
            in.variant = ZR_VARIANT_SPECULAR;
            in.point_lights = true;
            with_normals();
            with_float_colors();
            with_faces();
            sides = ZR_SIDES_FRONT;
            break;
        case 13:
            in.family = ZR_FAMILY_ADD;
            in.variant = ZR_VARIANT_SPECULAR_TWO_STRIPS;
            in.point_lights = true;
            with_normals();
            with_float_colors();
            sides = ZR_SIDES_FRONT;
            break;
        case 14:
            in.family = ZR_FAMILY_ADD;
            in.variant = ZR_VARIANT_REFLECTION;
            in.point_lights = true;
            with_normals();
            with_float_colors();
            in.reflection_rotation = rotation;
            sides = ZR_SIDES_FRONT;
            break;
        case 15:
            in.family = ZR_FAMILY_ADD;
            in.variant = ZR_VARIANT_SPECULAR_TWO_STRIPS;
            in.point_lights = true;
            with_normals();
            with_float_colors();
            with_faces();
            sides = ZR_SIDES_BACK;
            break;
        case 16:
            in.family = ZR_FAMILY_ADD;
            in.variant = ZR_VARIANT_REFLECTION;
            in.point_lights = true;
            with_normals();
            with_float_colors();
            in.normalize = true;
            rp.raw_point_normals = ci.raw_point_normals = true;
            break;
        case 17:
            /* PROREAL on joints with normals: the projector and the hard step. */
            in.family = ZR_FAMILY_PROREAL;
            with_normals();
            with_float_colors();
            with_joints(4);
            in.normalize = true;
            with_projector(true);
            break;
        case 18:
            /* PROREAL on the map layout: the hard step on the table's normals. */
            in.family = ZR_FAMILY_PROREAL;
            in.variant = ZR_VARIANT_VERTEX_COLOR;
            with_byte_colors();
            with_table();
            with_projector(true);
            break;
        case 19:
            in.family = ZR_FAMILY_PROREAL;
            with_normals();
            with_float_colors();
            with_projector(false);
            break;
        case 20:
            /* The silhouette: no clip test, the alpha limit of 110. */
            in.family = ZR_FAMILY_TEX_ENV;
            in.no_clip_test = true;
            in.alpha_limit = 110.0f;
            with_normals();
            with_float_colors();
            with_joints(2);
            break;
        case 21:
            /* The silhouette for four joints: the flat alpha. */
            in.family = ZR_FAMILY_TEX_ENV;
            in.no_clip_test = true;
            in.alpha_limit = 110.0f;
            with_normals();
            with_joints(4);
            in.flat = true;
            in.flat_color = 110u << 24;
            break;
        case 22:
            /* The six lights and the split ambient on joints, with the point lights and the fade of
             * the alpha. */
            in.family = ZR_FAMILY_ENV;
            in.lights = &six[0];
            in.point_lights = true;
            in.alpha_fade = fade;
            with_normals();
            with_float_colors();
            with_joints(2);
            break;
        case 23:
            /* The lights of the run's material in place of the item's (below), with the shape blend. */
            in.lights = &six[1];
            in.point_lights = true;
            with_normals();
            with_byte_colors();
            with_shape(0.75f);
            break;
        case 24:
            /* Without normals: h is one half and only the ambient halves remain. */
            in.lights = &six[1];
            with_byte_colors();
            break;
        case 25:
            /* The vertex color program with the fade of the alpha. */
            in.lights = nullptr;
            in.variant = ZR_VARIANT_VERTEX_COLOR;
            in.alpha_fade = fade;
            with_float_colors();
            with_shape(0.5f);
            break;
        case 27:
            /* The highlight routine of the six-light program, with the point lights. */
            in.lights = &six[0];
            in.point_lights = true;
            in.six_program = ZR_MATERIAL_PROGRAM_HIGHLIGHT;
            with_normals();
            with_byte_colors();
            break;
        case 28:
            /* The highlight strip on joints, with the fade factor and the coordinates of the second
             * layer. */
            in.family = ZR_FAMILY_ENV;
            in.lights = &six[0];
            in.six_program = ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP;
            in.fade_specular = true;
            in.alpha_fade = fade;
            in.second_scroll[0] = 0.375f;
            in.second_scroll[1] = -0.25f;
            in.second_scale[0] = 4.0f;
            in.second_scale[1] = 2.0f;
            with_normals();
            with_float_colors();
            with_joints(2);
            sides = ZR_SIDES_BACK;
            break;
        case 29:
            /* The environment strip through the world matrix. */
            in.lights = &six[1];
            in.point_lights = true;
            in.six_program = ZR_MATERIAL_PROGRAM_ENVIRONMENT;
            in.second_scale[0] = 0.03125f;
            in.second_scale[1] = 0.0625f;
            std::memcpy(in.world, world, sizeof(world));
            with_normals();
            with_byte_colors();
            with_faces();
            sides = ZR_SIDES_FRONT;
            break;
        case 30:
            /* The vertex color program with the drop by two planes in the world. */
            in.lights = nullptr;
            in.variant = ZR_VARIANT_VERTEX_COLOR;
            in.plane_drop = planes;
            std::memcpy(in.world, world, sizeof(world));
            with_byte_colors();
            break;
        case 31:
            /* A copy of the picture: the coordinates from the screen place of a point near the
             * vertex, on joints with normals and their normalisation, with a flat color. */
            in.family = ZR_FAMILY_ENV;
            with_normals();
            with_joints(2);
            in.normalize = true;
            in.screen_sample = true;
            std::memcpy(in.screen_window, projection_window, sizeof(projection_window));
            in.flat = true;
            in.flat_color = 0x80808080u;
            break;
        case 32:
            /* The point highlight of the vertex colour program, with the multiply color. */
            in.lights = &lights;
            in.variant = ZR_VARIANT_VERTEX_COLOR;
            in.six_program = ZR_MATERIAL_PROGRAM_POINT_HIGHLIGHT;
            in.point[0] = 120.0f;
            in.point[1] = -80.0f;
            in.point[2] = 40.0f;
            with_normals();
            with_byte_colors();
            break;
        case 33:
            /* The emboss routine of the lit program on joints, with the lights of its material, a
             * plane fade it leaves out, the second layer's scale and both sides drawn. */
            in.family = ZR_FAMILY_ENV;
            in.lights = &six[1];
            in.alpha_fade = fade;
            in.second_scale[0] = 0.5f;
            in.second_scale[1] = 0.25f;
            with_emboss(0.75f);
            with_normals();
            with_float_colors();
            with_joints(2);
            break;
        case 34:
            /* The emboss routine of the vertex colour program with the point lights. */
            in.variant = ZR_VARIANT_VERTEX_COLOR;
            in.point_lights = true;
            in.second_scale[0] = 2.0f;
            in.second_scale[1] = 1.0f;
            with_emboss(0.5f);
            with_normals();
            with_byte_colors();
            break;
        case 35:
            /* The field program's LIGHT routine on joints, with the fade of its console loop. */
            in.family = ZR_FAMILY_ENV;
            in.lights = &field[0];
            in.alpha_fade = fade;
            with_normals();
            with_float_colors();
            with_joints(2);
            break;
        case 36:
            /* The same routine with the fade corrected, and without normals: A c alone. */
            in.lights = &field[1];
            in.alpha_fade = fade;
            with_byte_colors();
            break;
        case 37:
            /* The field program's highlight routine with the fade. */
            in.lights = &field[1];
            in.six_program = ZR_MATERIAL_PROGRAM_HIGHLIGHT;
            in.alpha_fade = fade;
            with_normals();
            with_float_colors();
            sides = ZR_SIDES_FRONT;
            with_faces();
            break;
        case 38:
            /* The field program's highlight strip on joints, its fade factor unused. */
            in.family = ZR_FAMILY_ENV;
            in.lights = &field[0];
            in.six_program = ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP;
            in.fade_specular = true;
            in.alpha_fade = fade;
            in.second_scroll[0] = -0.375f;
            in.second_scroll[1] = 0.125f;
            in.second_scale[0] = 2.0f;
            in.second_scale[1] = 4.0f;
            with_normals();
            with_byte_colors();
            with_joints(2);
            break;
        case 39:
            /* The field program's environment routine through the world matrix, with the fade. */
            in.lights = &field[0];
            in.six_program = ZR_MATERIAL_PROGRAM_ENVIRONMENT;
            in.alpha_fade = fade;
            in.second_scale[0] = 0.0625f;
            in.second_scale[1] = 0.03125f;
            std::memcpy(in.world, world, sizeof(world));
            with_normals();
            with_float_colors();
            break;
        case 40:
            /* The field program's emboss routine: the second program's, from the same record. */
            in.lights = &field[0];
            in.alpha_fade = fade;
            in.second_scale[0] = 0.5f;
            in.second_scale[1] = 0.75f;
            with_emboss(0.25f);
            with_normals();
            with_byte_colors();
            break;
        case 41:
            /* The map of Episode III: byte colors without normals or a table, the point lights by
             * distance alone, and the map program's move of the depth. */
            in.family = ZR_FAMILY_ADD;
            in.variant = ZR_VARIANT_VERTEX_COLOR;
            in.depth_offset = kMapDepthOffset;
            in.lights = &by_distance;
            in.point_lights = true;
            with_byte_colors();
            break;
        case 42:
            /* A run of the field program's environment routine (its material's lights) in an item of
             * the six-light program with point lights, which the routine leaves out. */
            in.family = ZR_FAMILY_ENV;
            in.lights = &field_run;
            in.point_lights = true;
            in.six_program = ZR_MATERIAL_PROGRAM_ENVIRONMENT;
            in.second_scale[0] = 0.125f;
            in.second_scale[1] = 0.25f;
            std::memcpy(in.world, world, sizeof(world));
            with_normals();
            with_float_colors();
            with_joints(2);
            break;
        default: {
            /* The drop shadow: one flat color from lane w of the ambient color. */
            in.family = ZR_FAMILY_DROP;
            with_joints(1);
            const uint32_t lane = color_byte(lights.ambient[3], 255.0f);
            in.flat = true;
            in.flat_color = lane | lane << 8 | lane << 16 | lane << 24;
            break;
        }
        }
        if (in.family == ZR_FAMILY_ENV || in.family == ZR_FAMILY_ADD_ENV) {
            in.fog_constant = true;
            in.fog_value = 117.5f;
            in.skinned = true;
        }
        rp.shape_lanes = ci.lanes = ci.lanes == 3 ? 3 : 4;
        in.sides = sides;
        ci.program = card_program(in.variant, in.normals != nullptr);
        const bool two_strips = in.variant == ZR_VARIANT_SPECULAR_TWO_STRIPS;
        const bool six_second = in.six_program == ZR_MATERIAL_PROGRAM_HIGHLIGHT_STRIP ||
                                in.six_program == ZR_MATERIAL_PROGRAM_ENVIRONMENT ||
                                in.six_program == ZR_MATERIAL_PROGRAM_EMBOSS;
        const bool reflect = in.variant == ZR_VARIANT_REFLECTION || six_second;
        /* The run's block record, behind the others in front of the arrays. */
        cb.record = static_cast<uint32_t>(base + run * kBlockWords);
        card_block_record(cb, u.words.data() + run * kBlockWords);
        /* The runs with the lights of their material: the item's record holds other lights. */
        const ZrLightParams *run_lights = in.lights;
        if (in.lights == &six[1] || in.lights == &field_run)
            in.lights = &six[0];
        const uint32_t item = card_add_item(frame, in, view_index, sides, ci);
        in.lights = run_lights;
        const uint32_t first_vertex = frame.vertices;
        const CardPlace place = card_add_run(frame, item, cb, start, n, in, card_add_material(frame, in), sides,
                                             in.family, in.variant,
                                             two_strips ? 1u : six_second ? 3u : reflect ? 2u : 0u);

        stage_prepare(work, in, n, rp);
        strip.assign(n, Zr2dVertex{});
        second.assign(n, Zr2dVertex{});
        highlight.assign(n, 0);
        clip_flags.assign(n, 0);
        beyond_flags.assign(n, 0);
        std::vector<float> xyz(static_cast<size_t>(n) * 3, 0.0f);
        stage_positions(in, n, strip.data(), clip_flags.data(), nullptr, beyond_flags.data(), xyz.data(), false);
        stage_colors(in, n, clip_flags.data(), strip.data(), two_strips ? highlight.data() : nullptr,
                     reflect ? second.data() : nullptr);
        skip_flags.assign(n, 0);
        if (sides != ZR_SIDES_BOTH)
            stage_face_test(in, n, skip_flags.data());
        if (in.plane_drop)
            stage_plane_drop(in, n, skip_flags.data());
        stage_ground_guard(in, n, beyond_flags.data(), skip_flags.data());
        const uint8_t *skip = skip_flags.data();
        triangles.clear();
        uint32_t rejected = 0, culled = 0;
        stage_assemble(clip_flags.data(), beyond_flags.data(), skip, n, triangles, rejected, culled);
        expected_counts.push_back(n - 2 - rejected - culled);
        expected_counts.push_back(rejected);
        expected_counts.push_back(culled);
        for (uint32_t i = 0; i < n; i++) {
            ZrGpuVertex g;
            zr_frame_convert(&strip[i], &g);
            if (!clip_flags[i]) {
                g.x = xyz[i * 3];
                g.y = xyz[i * 3 + 1];
                g.z = xyz[i * 3 + 2];
            }
            expected.push_back(g);
            expected_clip.push_back(clip_flags[i]);
            if (place.second != kNone) {
                Zr2dVertex s = {};
                if (!clip_flags[i]) {
                    s = reflect ? second[i] : strip[i];
                    if (two_strips)
                        s.rgba = highlight[i];
                }
                zr_frame_convert(&s, &g);
                if (!clip_flags[i]) {
                    g.x = xyz[i * 3];
                    g.y = xyz[i * 3 + 1];
                    g.z = xyz[i * 3 + 2];
                }
                if (expected_second.size() < place.second + i + 1) {
                    expected_second.resize(place.second + i + 1);
                    second_written.resize(place.second + i + 1, 0);
                }
                expected_second[place.second + i] = g;
                second_written[place.second + i] = 1;
            }
        }
        for (uint32_t corner : triangles)
            expected_triangles.push_back(first_vertex + corner);
    }

    std::vector<uint32_t> vertices, flags, indices, counts;
    bool ok = run_now(vc, &frame, kInteger, vertices, flags, indices, counts);
    uint32_t differ = 0;
    std::vector<uint32_t> kept;
    if (ok) {
        for (uint32_t v = 0; v < frame.vertices; v++) {
            if (std::memcmp(&vertices[v * 8ull], &expected[v], sizeof(ZrGpuVertex)) != 0 ||
                (flags[v] & 1) != expected_clip[v])
                differ++;
        }
        for (uint32_t v = 0; v < frame.seconds && v < second_written.size(); v++)
            if (second_written[v] &&
                std::memcmp(&vertices[(frame.vertices + v) * 8ull], &expected_second[v], sizeof(ZrGpuVertex)) != 0)
                differ++;
        for (uint32_t t = 0; t < frame.triangles; t++) {
            const uint32_t *tri = &indices[t * 3ull];
            if (tri[0] == tri[2] && tri[1] == tri[2])
                continue;
            kept.insert(kept.end(), tri, tri + 3);
        }
    }
    arena_free(vc, base, words, zr_context_submitted(c));
    std::fesetenv(&saved);
    const bool passed = ok && differ == 0 && kept == expected_triangles && counts == expected_counts;
    zlog_write(log_channel(), passed ? ZLOG_INFO : ZLOG_WARN,
               "the card's vertex stage test: %s (%u vertices and %u of second strips, %u differ, %zu of %u "
               "triangles kept, %zu by the processor, the counts of %u runs %s)",
               !ok ? "the passes did not run" : passed ? "passed" : "FAILED", frame.vertices, frame.seconds, differ,
               kept.size() / 3, frame.triangles, expected_triangles.size() / 3, kRuns,
               counts == expected_counts ? "equal" : "differ");
    return passed;
}

const char *stage_name(int stage) {
    static const char *const names[ZR_VERTEX_STAGE_COUNT] = {"precise", "fast", "very fast", "compare"};
    return stage >= 0 && stage < ZR_VERTEX_STAGE_COUNT ? names[stage] : "?";
}

} // namespace

int zr_scene_set_vertex_stage(ZrContext *c, int stage, int compare_native) {
    zr_vstage::Context *vc = c ? zr_frame_vstage_context(c) : nullptr;
    if (!vc)
        return ZR_VERTEX_STAGE_PRECISE;
    if (stage < 0 || stage >= ZR_VERTEX_STAGE_COUNT)
        stage = ZR_VERTEX_STAGE_PRECISE;
    zr_vstage::requested_mode(vc).store(stage);
    zr_vstage::compare_native(vc).store(compare_native ? 1 : 0);
    int use = stage;
    if (stage != ZR_VERTEX_STAGE_PRECISE) {
        std::atomic<int> &card = zr_vstage::card_state(vc);
        if (card.load() == 0) {
            zr_context_finish(c);
            const bool built = zr_vstage::build(vc, zr_vstage::kInteger);
            const bool passed = built && card_self_test(c, vc);
            card.store(passed ? 1 : -1);
            if (!passed)
                zlog_write(log_channel(), ZLOG_WARN,
                           "the vertex stage cannot run on this graphics card (%s): it stays on the processor for "
                           "this session",
                           !built ? "its passes cannot be built" : "its test gave other results");
        }
        if (card.load() < 0) {
            use = ZR_VERTEX_STAGE_PRECISE;
        } else if (stage == ZR_VERTEX_STAGE_VERY_FAST || (stage == ZR_VERTEX_STAGE_COMPARE && compare_native)) {
            zr_context_finish(c);
            if (!zr_vstage::build(vc, zr_vstage::kNative)) {
                /* The integer passes give the same pictures as the processor at a little more
                 * cost on the card: the next best choice. */
                if (stage == ZR_VERTEX_STAGE_VERY_FAST)
                    use = ZR_VERTEX_STAGE_FAST;
                zr_vstage::compare_native(vc).store(0);
            }
        }
    }
    if (zr_vstage::active_mode(vc).exchange(use) != use || use != stage)
        zlog_write(log_channel(), ZLOG_INFO, "vertex stage: %s%s%s", stage_name(use),
                   use != stage ? ", asked for " : "", use != stage ? stage_name(stage) : "");
    return use;
}

int zr_scene_vertex_stage(ZrContext *c) {
    zr_vstage::Context *vc = c ? zr_frame_vstage_context(c) : nullptr;
    return vc ? zr_vstage::active_mode(vc).load() : ZR_VERTEX_STAGE_PRECISE;
}

int zr_scene_set_lighting(ZrContext *c, int mode) {
    if (!c)
        return ZR_LIGHTING_VERTEX;
    int use = mode == ZR_LIGHTING_PIXEL ? ZR_LIGHTING_PIXEL : ZR_LIGHTING_VERTEX;
    if (use == ZR_LIGHTING_PIXEL) {
        zr_context_finish(c);
        if (!zr_gpu_lighting_supported(zr_context_gpu(c)))
            use = ZR_LIGHTING_VERTEX;
    }
    if (zr_context_lighting(c).exchange(use) != use || use != mode)
        zlog_write(log_channel(), ZLOG_INFO, "lighting: %s%s", use == ZR_LIGHTING_PIXEL ? "per pixel" : "per vertex",
                   use != mode ? ", per pixel cannot be drawn on this device" : "");
    return use;
}

int zr_scene_lighting(ZrContext *c) {
    return c ? zr_context_lighting(c).load() : ZR_LIGHTING_VERTEX;
}

void zr_scene_set_mipmaps(ZrContext *c, int mode) {
    if (!c)
        return;
    const int use = mode == ZR_MIPMAPS_SCENERY ? ZR_MIPMAPS_SCENERY : ZR_MIPMAPS_ORIGINAL;
    if (level_options(c).mipmaps.exchange(use) != use)
        zlog_write(log_channel(), ZLOG_INFO, "texture levels: %s", use == ZR_MIPMAPS_SCENERY ? "scenery" : "original");
}

int zr_scene_mipmaps(ZrContext *c) {
    return c ? level_options(c).mipmaps.load() : ZR_MIPMAPS_ORIGINAL;
}

void zr_scene_set_anisotropy(ZrContext *c, int samples) {
    if (!c)
        return;
    const int use = samples >= 16 ? 16 : samples >= 8 ? 8 : samples >= 4 ? 4 : samples >= 2 ? 2 : 1;
    if (level_options(c).anisotropy.exchange(use) != use)
        zlog_write(log_channel(), ZLOG_INFO, "anisotropy: %d", use);
}

int zr_scene_anisotropy(ZrContext *c) {
    return c ? level_options(c).anisotropy.load() : 1;
}

/* ---- Shadows ---- */

int zr_scene_set_shadows(ZrContext *c, int mode) {
    if (!c)
        return ZR_SHADOWS_ORIGINAL;
    int use = mode == ZR_SHADOWS_DYNAMIC ? ZR_SHADOWS_DYNAMIC : ZR_SHADOWS_ORIGINAL;
    bool refused = false;
    if (use == ZR_SHADOWS_DYNAMIC) {
        zr_context_finish(c);
        refused = !zr_gpu_shadows_supported(zr_context_gpu(c));
        if (refused)
            use = ZR_SHADOWS_ORIGINAL;
    }
    const int before = zr_context_shadows(c).exchange(use);
    /* The contact shadows of the dynamic shadows read the packed contact-id output, which the draws
     * write while a reader asks for it. */
    if (use == ZR_SHADOWS_DYNAMIC && before != ZR_SHADOWS_DYNAMIC)
        zr_context_outputs_ask_internal(c, 1 << ZR_GPU_OUTPUT_CONTACT);
    else if (use != ZR_SHADOWS_DYNAMIC && before == ZR_SHADOWS_DYNAMIC)
        zr_context_outputs_release_internal(c, 1 << ZR_GPU_OUTPUT_CONTACT);
    if (before != use || refused)
        zlog_write(log_channel(), ZLOG_INFO, "shadows: %s%s", use == ZR_SHADOWS_DYNAMIC ? "dynamic" : "the original's",
                   refused ? ", shadow maps cannot be drawn on this device" : "");
    return use;
}

int zr_scene_shadows(ZrContext *c) {
    return c ? zr_context_shadows(c).load() : ZR_SHADOWS_ORIGINAL;
}

void zr_scene_set_shadow_size(ZrContext *c, int size) {
    if (!c)
        return;
    const int clamped = std::clamp(size, 512, 4096);
    int pot = 512;
    while (pot < 4096 && pot * 2 <= clamped)
        pot *= 2;
    if (pot < 4096 && clamped - pot > pot * 2 - clamped)
        pot *= 2;
    zr_context_shadow_size(c).store(pot);
}

void zr_scene_set_shadow_strength(ZrContext *c, float strength) {
    if (c)
        zr_context_shadow_strength(c).store(!(strength > 0.0f) ? 0.0f : strength > 2.0f ? 2.0f : strength);
}

void zr_scene_set_shadow_softness(ZrContext *c, float softness) {
    if (c)
        zr_context_shadow_softness(c).store(!(softness > 0.0f) ? 0.0f : softness > 2.0f ? 2.0f : softness);
}

void zr_scene_set_shadow_scale(ZrContext *c, float scale) {
    if (c)
        zr_context_shadow_scale(c).store(!(scale > 0.0625f) ? 0.0625f : scale > 64.0f ? 64.0f : scale);
}

namespace {

/* How far from the camera the cascades reach (the field's cameras look down on places where enemies
 * walk 50 and more from the camera, and their shadows are there to see), the share of that distance over which the shadows fade out at its
 * end, how the view is split among them (0 evenly, 1 by equal ratios), how far toward the light a
 * caster may stand in front of its cascade, the normal offset of a receiver in texels and its depth
 * bias in texels of depth. */
const float kShadowDistance = 60.0f;
const float kShadowFade = 0.2f;
const float kShadowSplit = 0.8f;
const float kShadowReach = 400.0f;
/* How far below its caster's ground a receiver keeps the whole shadow, and over what length the
 * shadow fades out below that, times the world's shadow scale (ZrGpuShadowReceive.floors). */
const float kShadowFloorMargin = 1.0f;
const float kShadowFloorFade = 0.5f;
const float kShadowNormalOffset = 1.5f;
const float kShadowDepthBias = 1.0f;
/* The share of a receiver's color a shadow takes away at a strength of 1, the same for every
 * caster: 45 / 128, the darkness of the principals' shadows in the original's events. */
const float kShadowDarkness = 45.0f / 128.0f;
/* The spacing of the filter's samples at a softness of 1: kShadowSoftTexels texels of a map of
 * kShadowSoftSize texels along a side, so that the edges are as wide in the world at every size. */
const float kShadowSoftTexels = 1.25f;
const float kShadowSoftSize = 2048.0f;
/* A shadow direction whose part across the ground is below this share of its rise falls straight
 * down: it leans kShadowOverheadTilt from vertical instead. No shadow leans more than
 * kShadowMostTilt from vertical. Without another light across the ground an overhead shadow leans
 * away from kShadowFixedAcross, a direction of the world across the ground toward the light. */
const float kShadowOverhead = 0.2f;
const float kShadowOverheadTilt = 20.0f * 3.14159265f / 180.0f;
const float kShadowMostTilt = 60.0f * 3.14159265f / 180.0f;
const float kShadowFixedAcross[2] = {0.70710678f, 0.70710678f};
/* The arena's first size, in vertices and indices. */
const uint64_t kShadowArenaVertices = 1u << 19, kShadowArenaIndices = 3u << 19;

inline float dot3f(const float *a, const float *b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void normalize3(float *v) {
    const float length = std::sqrt(dot3f(v, v));
    if (length > 0.0f)
        for (int k = 0; k < 3; k++)
            v[k] /= length;
}

void cross3(const float *a, const float *b, float *out) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

/* The cascades a sphere reaches, one bit each. */
int shadow_mask(const Scene::ShadowPass &sp, const float sphere[4]) {
    const float x = dot3f(sphere, sp.right), y = dot3f(sphere, sp.up), z = dot3f(sphere, sp.forward);
    const float r = std::fabs(sphere[3]);
    int mask = 0;
    for (int k = 0; k < sp.count; k++) {
        const Scene::ShadowPass::Cascade &c = sp.cascade[k];
        if (std::fabs(x - c.x) <= c.radius + r && std::fabs(y - c.y) <= c.radius + r && z - r <= c.z + c.radius &&
            z + r >= c.z - c.radius - sp.reach)
            mask |= 1 << k;
    }
    return mask;
}

/* The block's arrays in the casters' arena, written into the frame's uploads when the arena does not
 * hold them. Null when the arena has no room left: the next pass starts a larger one. */
const ZrModel::ShadowBlock *shadow_block(ZrFrame *f, Scene &scene, ZrModel *model, uint32_t index) {
    zr_shadow::Arena &arena = zr_context_shadow_arena(zr_frame_context(f));
    if (model->shadow.size() != model->blocks.size())
        model->shadow.assign(model->blocks.size(), ZrModel::ShadowBlock{});
    ZrModel::ShadowBlock &sb = model->shadow[index];
    if (sb.generation == arena.generation)
        return &sb;
    const Block &block = model->blocks[index];
    const uint32_t n = block.info.vertex_count;
    const float *positions = reinterpret_cast<const float *>(model->section[kSecPositions]);
    const float *tex_t = reinterpret_cast<const float *>(model->section[kSecTexT]);
    /* The triangles of each strip, without those of no area (the strips' joins). */
    std::vector<uint32_t> indices;
    std::vector<uint32_t> run_first, run_count;
    for (uint32_t r = 0; r < block.info.run_count; r++) {
        const Run &run = model->runs[block.info.first_run + r];
        const uint32_t local = run.first_vertex - block.first_vertex;
        run_first.push_back(static_cast<uint32_t>(indices.size()));
        for (uint32_t i = 2; i < run.vertex_count; i++) {
            const uint32_t t[3] = {local + i - 2, local + i - 1, local + i};
            const float *p[3];
            for (int k = 0; k < 3; k++)
                p[k] = positions + (block.first_vertex + t[k]) * 4ull;
            float e1[3], e2[3], c[3];
            for (int k = 0; k < 3; k++) {
                e1[k] = p[1][k] - p[0][k];
                e2[k] = p[2][k] - p[0][k];
            }
            cross3(e1, e2, c);
            if (!(dot3f(c, c) > 0.0f))
                continue;
            indices.insert(indices.end(), t, t + 3);
        }
        run_count.push_back(static_cast<uint32_t>(indices.size()) - run_first.back());
    }
    if (arena.vertex_used + n > arena.vertex_capacity || arena.index_used + indices.size() > arena.index_capacity) {
        arena.full = true;
        return nullptr;
    }
    zr_shadow::Frame &out = *scene.shadow.out;
    const bool skin = (block.info.arrays & ZR_ARRAY_SKIN) != 0;
    const size_t at = out.vertices.size();
    out.vertices.resize(at + n);
    for (uint32_t i = 0; i < n; i++) {
        ZrGpuShadowVertex &v = out.vertices[at + i];
        const float *p = positions + (block.first_vertex + i) * 4ull;
        v.position[0] = p[0];
        v.position[1] = p[1];
        v.position[2] = p[2];
        v.s = p[3];
        v.t = tex_t[block.first_vertex + i];
        if (skin) {
            std::memcpy(v.joints, model->section[kSecJointIndices] + (block.first[5] + i) * 4ull, 4);
            std::memcpy(v.weights,
                        reinterpret_cast<const float *>(model->section[kSecJointWeights]) + (block.first[6] + i) * 4ull,
                        16);
        } else {
            std::memset(v.joints, 0xFF, 4);
            std::memset(v.weights, 0, 16);
        }
    }
    out.vertex_offsets.push_back(arena.vertex_used);
    out.vertex_counts.push_back(n);
    out.index_offsets.push_back(arena.index_used);
    out.index_counts.push_back(static_cast<uint32_t>(indices.size()));
    out.indices.insert(out.indices.end(), indices.begin(), indices.end());
    sb.generation = arena.generation;
    sb.base_vertex = static_cast<uint32_t>(arena.vertex_used);
    sb.first_index = static_cast<uint32_t>(arena.index_used);
    sb.run_first = std::move(run_first);
    sb.run_count = std::move(run_count);
    arena.vertex_used += n;
    arena.index_used += indices.size();
    return &sb;
}

/* Smooth shadow direction tracking across consecutive frames of the same context, resetting on
 * camera cuts, scale changes, or skipped shadow frames. */
struct ShadowSmooth {
    std::mutex mutex;
    ZrContext *context = nullptr;
    uint64_t last_sequence = 0;
    bool valid = false;
    float dir[3] = {};
    float cam_pos[3] = {};
    float cam_z[3] = {};
    float scale = 1.0f;
    std::chrono::steady_clock::time_point last_time = {};
    /* The texels along a side of a whole cascade that its window was last drawn at (shadow_window). */
    float density[zr_shadow::kCascades] = {};
    /* The frames for which the wide window stays after the small one last did not do (choose_window). */
    int wide_left = 0;
};
ShadowSmooth shadow_smooth;

/* The texels along a side of the map's layers when each holds only the part of its cascade in which casters stand, 0
 * when it holds the whole cascade. Only characters and objects cast, so most of a layer is empty, and a phone's card pays
 * for every texel. small: the usual window. wide: the one taken while the casters of a cascade stand too far apart for
 * kShadowWindowLeast in the small one; a cascade whose casters do not fit there either gets coarser alone.
 * ZOHAR_SHADOW_WINDOW gives both one size, 0 for none. */
struct ShadowWindowSizes {
    int small = 0, wide = 0;
};
const ShadowWindowSizes &shadow_window() {
    static const ShadowWindowSizes sizes = [] {
        if (const char *env = std::getenv("ZOHAR_SHADOW_WINDOW")) {
            const int asked = std::atoi(env);
            const int side = asked == 512 || asked == 1024 || asked == 2048 || asked == 4096 ? asked : 0;
            return ShadowWindowSizes{side, side};
        }
        return zr_phone_ways() ? ShadowWindowSizes{1024, 2048} : ShadowWindowSizes{};
    }();
    return sizes;
}
/* The wide window is taken when a cascade gets coarser than both: the texels a whole cascade has along a side in the
 * quality medium, from which the high one does not differ to the eye under the filter's width, and a texel of this many
 * metres, as in the cascades near the camera (radii of 3 and 8 metres in a battle). */
const float kShadowWindowLeast = 2048.0f, kShadowWindowTexel = 0.022f;
/* Frames; each change of the size may cost one. */
const int kShadowWideFrames = 600;

} // namespace

int zr_scene_shadow_begin(ZrFrame *f, const ZrViewCamera *camera, uint32_t light_set, const float direction[3]) {
    Scene &scene = *scene_of(f);
    Scene::ShadowPass &sp = scene.shadow;
    sp.open = sp.active = false;
    if (scene.shadows != ZR_SHADOWS_DYNAMIC || !camera || !(camera->flags & ZR_VIEW_CAMERA_VALID) || light_set == 0 ||
        light_set > scene.light_sets.size())
        return 0;
    const ZrSceneLightSet &set = scene.light_sets[light_set - 1];
    if (set.key_light < 0 || set.key_light > 2)
        return 0;
    const float near_z = std::max(camera->near_z, 0.05f);
    const float far_z = std::min(camera->far_z, kShadowDistance * scene.shadow_scale);
    if (!(far_z > near_z))
        return 0;
    sp.key_light = set.key_light;
    /* The light: the direction the caller's own shadows fall along, or the key light's. */
    const float *d = direction ? direction : set.direction[set.key_light];
    for (int k = 0; k < 3; k++)
        sp.direction[k] = d[k];
    normalize3(sp.direction);
    if (!(dot3f(sp.direction, sp.direction) > 0.5f))
        return 0;
    /* Its direction across the ground and its tilt from vertical. A light near overhead smoothly
     * blends toward a fallback horizontal direction (another shining light across the ground, or
     * kShadowFixedAcross) and kShadowOverheadTilt across [0.1 * |y|, 0.3 * |y|] so crossing
     * kShadowOverhead never snaps. */
    const float across = std::hypot(sp.direction[0], sp.direction[2]);
    const float abs_y = std::fabs(sp.direction[1]);
    const float low = 0.1f * abs_y;
    const float high = 0.3f * abs_y;
    float toward[2] = {kShadowFixedAcross[0], kShadowFixedAcross[1]};
    float tilt = kShadowOverheadTilt;
    if (across >= high && across > 0.0f) {
        toward[0] = sp.direction[0] / across;
        toward[1] = sp.direction[2] / across;
        tilt = std::min(std::atan2(across, sp.direction[1]), kShadowMostTilt);
    } else {
        float fallback[2] = {kShadowFixedAcross[0], kShadowFixedAcross[1]};
        for (int j = 0; j < 3; j++) {
            const float *o = set.direction[j];
            const float o_across = std::hypot(o[0], o[2]);
            const bool shines = set.color[j][0] > 0.0f || set.color[j][1] > 0.0f || set.color[j][2] > 0.0f;
            if (j != set.key_light && shines && o_across > kShadowOverhead * std::fabs(o[1])) {
                fallback[0] = o[0] / o_across;
                fallback[1] = o[2] / o_across;
                break;
            }
        }
        if (across <= low || !(high > low)) {
            toward[0] = fallback[0];
            toward[1] = fallback[1];
            tilt = kShadowOverheadTilt;
        } else {
            const float u = (across - low) / (high - low);
            const float w = u * u * (3.0f - 2.0f * u);
            const float raw_toward[2] = {sp.direction[0] / across, sp.direction[2] / across};
            float bx = (1.0f - w) * fallback[0] + w * raw_toward[0];
            float bz = (1.0f - w) * fallback[1] + w * raw_toward[1];
            const float blen = std::hypot(bx, bz);
            if (blen > 1e-4f) {
                toward[0] = bx / blen;
                toward[1] = bz / blen;
            } else {
                toward[0] = -fallback[1];
                toward[1] = fallback[0];
            }
            const float raw_tilt = std::min(std::atan2(across, sp.direction[1]), kShadowMostTilt);
            tilt = (1.0f - w) * kShadowOverheadTilt + w * raw_tilt;
        }
    }
    sp.direction[0] = std::sin(tilt) * toward[0];
    sp.direction[1] = std::cos(tilt);
    sp.direction[2] = std::sin(tilt) * toward[1];

    float view_z[3] = {camera->view[2], camera->view[6], camera->view[10]};
    normalize3(view_z);
    /* Camera-cut-aware smooth direction slewing across consecutive frames of continuous gameplay. */
    const auto now = std::chrono::steady_clock::now();
    ZrContext *const ctx = zr_frame_context(f);
    {
        std::lock_guard<std::mutex> lock(shadow_smooth.mutex);
        const float raw_dt =
            shadow_smooth.valid ? std::chrono::duration<float>(now - shadow_smooth.last_time).count() : 0.0f;
        bool snap = !shadow_smooth.valid || shadow_smooth.context != ctx ||
                    scene.sequence != shadow_smooth.last_sequence + 1 || shadow_smooth.scale != scene.shadow_scale ||
                    raw_dt > 0.5f;
        if (!snap) {
            const float dx = camera->position[0] - shadow_smooth.cam_pos[0];
            const float dy = camera->position[1] - shadow_smooth.cam_pos[1];
            const float dz = camera->position[2] - shadow_smooth.cam_pos[2];
            const float max_step = 3.0f * scene.shadow_scale;
            if (dx * dx + dy * dy + dz * dz > max_step * max_step || dot3f(view_z, shadow_smooth.cam_z) < 0.85f)
                snap = true;
        }
        if (snap) {
            for (int k = 0; k < 3; k++)
                shadow_smooth.dir[k] = sp.direction[k];
        } else {
            const float dot = dot3f(shadow_smooth.dir, sp.direction);
            if (dot >= 0.99999f) {
                for (int k = 0; k < 3; k++)
                    shadow_smooth.dir[k] = sp.direction[k];
            } else {
                const float dt = std::clamp(raw_dt, 1.0f / 240.0f, 1.0f / 15.0f);
                const float alpha = 1.0f - std::exp(-dt * 8.0f);
                float blended[3];
                for (int k = 0; k < 3; k++)
                    blended[k] = shadow_smooth.dir[k] + alpha * (sp.direction[k] - shadow_smooth.dir[k]);
                if (dot < -0.95f)
                    blended[1] += 0.25f;
                normalize3(blended);
                const float min_y = std::cos(kShadowMostTilt);
                if (blended[1] < min_y) {
                    blended[1] = min_y;
                    const float horiz = std::hypot(blended[0], blended[2]);
                    const float target_horiz = std::sin(kShadowMostTilt);
                    if (horiz > 1e-6f) {
                        blended[0] *= target_horiz / horiz;
                        blended[2] *= target_horiz / horiz;
                    }
                }
                normalize3(blended);
                for (int k = 0; k < 3; k++)
                    shadow_smooth.dir[k] = blended[k];
            }
        }
        for (int k = 0; k < 3; k++) {
            sp.direction[k] = shadow_smooth.dir[k];
            shadow_smooth.cam_pos[k] = camera->position[k];
            shadow_smooth.cam_z[k] = view_z[k];
        }
        shadow_smooth.context = ctx;
        shadow_smooth.last_sequence = scene.sequence;
        shadow_smooth.scale = scene.shadow_scale;
        shadow_smooth.last_time = now;
        shadow_smooth.valid = true;
    }

    /* The light's axes: forward along the light's travel, right and up across it. */
    for (int k = 0; k < 3; k++)
        sp.forward[k] = -sp.direction[k];
    float world_up[3] = {0.0f, 1.0f, 0.0f};
    if (std::fabs(sp.forward[1]) > 0.99f) {
        world_up[0] = 1.0f;
        world_up[1] = 0.0f;
    }
    cross3(world_up, sp.forward, sp.right);
    normalize3(sp.right);
    cross3(sp.forward, sp.right, sp.up);

    /* The cascades: the view from near to the shadows' distance, split between equal steps and equal
     * ratios. Each slice's sphere is centred on the view's axis where it is smallest, so that its
     * size depends on the camera's projection alone and does not change while the camera moves. */
    sp.reach = kShadowReach * scene.shadow_scale;
    sp.distance = far_z;
    const float spread = camera->tan_half_fov * camera->tan_half_fov * (1.0f + camera->aspect * camera->aspect);
    /* The depth in the view grows away from the camera, along -view_z. */
    for (int k = 0; k < 3; k++)
        sp.view[k] = -view_z[k];
    sp.view[3] = dot3f(view_z, camera->position);
    const int count = zr_shadow::kCascades;
    const int size = scene.shadow_size;
    float split[zr_shadow::kCascades + 1];
    for (int k = 0; k <= count; k++) {
        const float t = static_cast<float>(k) / count;
        split[k] = kShadowSplit * near_z * std::pow(far_z / near_z, t) + (1.0f - kShadowSplit) * (near_z + (far_z - near_z) * t);
    }
    for (int k = 0; k < count; k++) {
        const float a = split[k], b = split[k + 1];
        float c = (a + b) * (1.0f + spread) * 0.5f;
        float radius = 0.0f;
        if (c >= b) {
            c = b;
            radius = b * std::sqrt(spread);
        } else {
            radius = std::sqrt((b - c) * (b - c) + b * b * spread);
        }
        /* In steps of a sixteenth of a unit, so that rounding does not change it between frames. */
        radius = std::ceil(radius * 16.0f) / 16.0f;
        float centre[3];
        for (int i = 0; i < 3; i++)
            centre[i] = camera->position[i] - view_z[i] * c;
        Scene::ShadowPass::Cascade &cascade = sp.cascade[k];
        const float texel = 2.0f * radius / static_cast<float>(size);
        cascade.radius = radius;
        cascade.x = std::floor(dot3f(centre, sp.right) / texel) * texel;
        cascade.y = std::floor(dot3f(centre, sp.up) / texel) * texel;
        cascade.z = dot3f(centre, sp.forward);
        cascade.nearest = cascade.z - radius;
        cascade.has_casters = false;
    }
    sp.receiver_seen.clear();
    sp.count = count;
    zr_shadow::Arena &arena = zr_context_shadow_arena(zr_frame_context(f));
    if (arena.generation == 0 || arena.full) {
        arena.generation++;
        arena.vertex_capacity = std::max(kShadowArenaVertices, arena.vertex_capacity * (arena.full ? 2 : 1));
        arena.index_capacity = std::max(kShadowArenaIndices, arena.index_capacity * (arena.full ? 2 : 1));
        arena.vertex_used = arena.index_used = 0;
        if (arena.full)
            zlog_write(log_channel(), ZLOG_INFO, "the shadow casters' arena grows to %llu vertices and %llu indices",
                       static_cast<unsigned long long>(arena.vertex_capacity),
                       static_cast<unsigned long long>(arena.index_capacity));
        arena.full = false;
    }
    sp.owners.clear();
    sp.owner_bounds.clear();
    sp.casters.clear();
    static const bool trims = zr_phone_way("ZOHAR_SHADOW_TRIM");
    sp.trim = trims;
    sp.out = zr_frame_shadow(f);
    sp.out->clear();
    sp.out->windowed = shadow_window().small > 0;
    sp.out->size = sp.out->windowed ? std::min(shadow_window().small, size) : size;
    sp.out->generation = arena.generation;
    sp.out->vertex_capacity = arena.vertex_capacity;
    sp.out->index_capacity = arena.index_capacity;
    /* The contact shadows of the frame, with the pass's light set, whose key light's share a lit
     * surface loses. */
    sp.out->contact = true;
    sp.out->contact_strength = zr_contact::kStrength;
    sp.out->contact_length = zr_contact::kLength * zr_picture::kCharacterHeight * scene.shadow_scale;
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++) {
            sp.out->light_direction[j][i] = set.direction[j][i];
            sp.out->light_color[j][i] = set.color[j][i];
        }
    for (int i = 0; i < 3; i++)
        sp.out->light_ambient[i] = set.ambient[i];
    sp.out->light_key = set.key_light;
    sp.open = true;
    return 1;
}

int zr_scene_shadow_cull(ZrFrame *f, const ZrCullBlock *block) {
    Scene &scene = *scene_of(f);
    return scene.shadow.open && block ? shadow_mask(scene.shadow, block->sphere) : 0;
}

namespace {

/* Widens a sphere to the smallest one that also holds the sphere around a block's box, brought to the world by m. */
void sphere_hold_box(float sphere[4], const Block &block, const float *m) {
    float half[3], centre[3], apart[3], far2 = 0.0f;
    for (int i = 0; i < 3; i++) {
        centre[i] = m[12 + i];
        half[i] = 0.5f * (block.local_max[i] - block.local_min[i]);
    }
    for (int row = 0; row < 3; row++)
        for (int i = 0; i < 3; i++)
            centre[i] += m[row * 4 + i] * 0.5f * (block.local_min[row] + block.local_max[row]);
    for (int corner = 0; corner < 4; corner++) { /* the other four lie opposite, as far away */
        const float x = half[0], y = (corner & 1) ? half[1] : -half[1], z = (corner & 2) ? half[2] : -half[2];
        const float away[3] = {m[0] * x + m[4] * y + m[8] * z, m[1] * x + m[5] * y + m[9] * z,
                               m[2] * x + m[6] * y + m[10] * z};
        far2 = std::max(far2, dot3f(away, away));
    }
    for (int i = 0; i < 3; i++)
        apart[i] = centre[i] - sphere[i];
    const float distance = std::sqrt(dot3f(apart, apart)), radius = std::sqrt(far2);
    if (distance + radius <= sphere[3])
        return;
    if (distance + sphere[3] <= radius) {
        std::copy(centre, centre + 3, sphere);
        sphere[3] = radius;
        return;
    }
    const float both = 0.5f * (distance + sphere[3] + radius);
    for (int i = 0; i < 3; i++)
        sphere[i] += apart[i] * ((both - sphere[3]) / distance);
    sphere[3] = both;
}

} // namespace

void zr_scene_shadow_draw(ZrFrame *f, const ZrDrawItem *item, const float sphere[4]) {
    Scene &scene = *scene_of(f);
    Scene::ShadowPass &sp = scene.shadow;
    if (!sp.open || !item || !sphere)
        return;
    ZrModel *model = item->model;
    const uint32_t family = item->family;
    if (!model || item->block >= model->blocks.size() ||
        (family != ZR_FAMILY_PLAIN && family != ZR_FAMILY_ENV && family != ZR_FAMILY_ADD &&
         family != ZR_FAMILY_ADD_ENV))
        return;
    const Block &block = model->blocks[item->block];
    /* A block lit by its vertex colors, the painted light of Episode I's map layout, casts nothing. */
    if (map_layout_block(*model, block))
        return;
    /* Opaque, or cut by an alpha test: a blended or added draw casts nothing. When per-material
     * states are given, each run is tested individually below. */
    if (!item->material_states) {
        const bool tested = item->state.alpha_test != ZR_ATEST_ALWAYS && item->state.alpha_test != ZR_ATEST_NEVER;
        if (item->state.alpha_test == ZR_ATEST_NEVER || (item->state.blend != ZR_BLEND_NONE && !tested))
            return;
    }
    /* Episode I's sphere of a rigid part leaves the scale of its matrix out. Where the spheres only pick the cascades that
     * takes nothing away; where they bound the shadows (sp.trim, windowed) a part drawn larger needs it. No further than
     * the corners of the part's own box: the spheres of Episodes II and III hold the scale already. */
    const float *const own_sphere = sphere;
    const float own_radius = std::fabs(sphere[3]);
    float scaled[4];
    if (sp.trim || (sp.out && sp.out->windowed)) {
        const float *m = item->world_matrix ? item->world_matrix : item->part_matrix;
        const bool jointed = item->bone_matrices && (block.info.arrays & ZR_ARRAY_SKIN) != 0;
        const bool held = (item->flags & ZR_ITEM_HELD) != 0;
        float scale = 1.0f;
        for (int row = 0; m && !jointed && !held && row < 3; row++)
            scale = std::max(scale, std::sqrt(dot3f(m + row * 4, m + row * 4)));
        std::copy(sphere, sphere + 4, scaled);
        scaled[3] = own_radius * scale;
        if (scale > 1.0f && block.bounds_valid) {
            float far2 = 0.0f;
            for (int corner = 0; corner < 8; corner++) {
                const float p[3] = {(corner & 1) ? block.local_max[0] : block.local_min[0],
                                    (corner & 2) ? block.local_max[1] : block.local_min[1],
                                    (corner & 4) ? block.local_max[2] : block.local_min[2]};
                float away[3];
                for (int i = 0; i < 3; i++)
                    away[i] = m[i] * p[0] + m[4 + i] * p[1] + m[8 + i] * p[2] + m[12 + i] - sphere[i];
                far2 = std::max(far2, dot3f(away, away));
            }
            scaled[3] = std::max(own_radius, std::min(scaled[3], std::sqrt(far2)));
        }
        /* The end of a weapon that reaches out of its holder's sphere would be cut off as well. */
        if (held && m && block.bounds_valid)
            sphere_hold_box(scaled, block, m);
        sphere = scaled;
    }
    const int mask = shadow_mask(sp, sphere);
    if (!mask)
        return;

    /* The runs, joined where they follow each other with the same image and alpha test (or none). */
    const ZrModel::ShadowBlock *sb = nullptr;
    const BoundSet *bound = nullptr;
    bool bound_looked = false;
    auto &ranges = sp.scratch_ranges;
    ranges.clear();
    uint32_t range_material = kNone; /* the material of the range before, whose image and test are known */
    for (uint32_t r = 0; r < block.info.run_count; r++) {
        const Run &run = model->runs[block.info.first_run + r];
        const ZrState &run_state =
            (item->material_states && run.material < item->material_count) ? item->material_states[run.material] : item->state;
        if (run_state.alpha_test == ZR_ATEST_NEVER)
            continue;
        const bool run_tested = run_state.alpha_test != ZR_ATEST_ALWAYS;
        if (run_state.blend != ZR_BLEND_NONE && !run_tested)
            continue;
        if (!sb) {
            sb = shadow_block(f, scene, model, item->block);
            if (!sb)
                return;
        }
        const uint32_t count = sb->run_count[r];
        if (count == 0)
            continue;
        /* A strip of the same material and state has the range's image, test and window: nothing to look up again. */
        if (!ranges.empty() && !item->material_states && (run.material == range_material || !run_tested)) {
            const uint32_t next = sb->first_index + sb->run_first[r];
            if (ranges.back().first + ranges.back().count == next) {
                ranges.back().count += count;
            } else {
                Scene::ShadowPass::ShadowRange more = ranges.back();
                more.first = next;
                more.count = count;
                ranges.push_back(more);
            }
            continue;
        }
        range_material = run.material;
        /* The cut-outs of a texture animation follow its frame. */
        const uint32_t shown = shown_material(model, run.material, scene.logic);
        const Material &material = model->materials[shown];
        ZrImage *image = nullptr;
        float map[4] = {1.0f, 0.0f, 1.0f, 0.0f};
        int sampler = 0;
        if (run_tested && item->texture_set && !(item->flags & ZR_ITEM_STATE_TEXTURE) && material.texture.mode != 0 &&
            material.texture.alpha_from_texture) {
            if (!bound_looked) {
                bound = bound_set(model, item->texture_set);
                bound_looked = true;
                if (bound)
                    prewarm_bound_images(item->texture_set, bound);
            }
            if (bound) {
                const uint32_t index = bound->images[shown * 2ull];
                image = index != kNone ? zr_texture_set_image(item->texture_set, index) : nullptr;
                if (image) {
                    ZrState state = run_state;
                    window_state(material.texture, image, state, map);
                    sampler = (state.filter_linear ? ZR_SAMPLER_LINEAR : 0) | (state.clamp_u ? ZR_SAMPLER_CLAMP_U : 0) |
                              (state.clamp_v ? ZR_SAMPLER_CLAMP_V : 0);
                }
            }
        }
        const uint8_t range_atest = image ? run_state.alpha_test : ZR_ATEST_ALWAYS;
        const uint8_t range_aref = image ? run_state.alpha_ref : 0;
        const uint32_t first = sb->first_index + sb->run_first[r];
        if (!ranges.empty() && ranges.back().first + ranges.back().count == first && ranges.back().image == image &&
            ranges.back().alpha_test == range_atest && ranges.back().alpha_ref == range_aref &&
            (!image || (ranges.back().sampler == sampler && std::memcmp(ranges.back().window, map, sizeof(map)) == 0))) {
            ranges.back().count += count;
            continue;
        }
        ranges.push_back(Scene::ShadowPass::ShadowRange{
            first, count, image, sampler, range_atest, range_aref, {map[0], map[1], map[2], map[3]}});
    }
    if (ranges.empty())
        return;
    zr_shadow::Frame &out = *sp.out;

    const float r = std::fabs(sphere[3]);
    const float cx = dot3f(sphere, sp.right);
    const float cy = dot3f(sphere, sp.up);
    const float z = dot3f(sphere, sp.forward);
    for (int k = 0; k < sp.count && !sp.trim; k++) {
        if (mask & (1 << k))
            sp.cascade[k].take(cx, cy, z, r);
    }

    /* The item: its matrix to the world and, for a skinned block of a skinned family, its joints. */
    ZrGpuShadowItem record = {};
    const float *world = item->world_matrix ? item->world_matrix : item->part_matrix;
    if (world) {
        std::memcpy(record.matrix, world, sizeof(record.matrix));
    } else {
        for (int k = 0; k < 4; k++)
            record.matrix[k * 5] = 1.0f;
    }
    const bool skin_family = family == ZR_FAMILY_ENV || family == ZR_FAMILY_ADD_ENV;
    if (skin_family && (block.info.arrays & ZR_ARRAY_SKIN) && block.info.joint_mode != 0 && item->bone_matrices &&
        item->bone_count > 0) {
        record.first_bone = static_cast<uint32_t>(out.bones.size() / 16);
        record.bone_count = static_cast<uint32_t>(item->bone_count);
        record.joint_mode = block.info.joint_mode;
        if (item->flags & ZR_ITEM_MIRROR_Y)
            record.flags |= ZR_GPU_SHADOW_MIRROR_Y;
        out.bones.insert(out.bones.end(), item->bone_matrices, item->bone_matrices + item->bone_count * 16ull);
    }
    /* The object's number in the map (shadow_owner_number), given at its first block. */
    record.owner = shadow_owner_number(sp, item->owner);
    if (item->owner != 0 && record.owner == 0 && sp.owners.size() < 0xFFFFFFu) {
        sp.owners.push_back(item->owner);
        sp.owner_bounds.push_back(
            {own_sphere[0], own_sphere[1], own_sphere[2], own_sphere[0], own_sphere[1], own_sphere[2]});
        record.owner = static_cast<uint32_t>(sp.owners.size());
    }
    if (record.owner != 0) {
        if (record.owner > out.max_owner)
            out.max_owner = record.owner;
        std::array<float, 6> &box = sp.owner_bounds[record.owner - 1];
        for (int i = 0; i < 3; i++) { /* the ground it stands on (zr_scene_shadow_end): by the spheres as given */
            box[i] = std::min(box[i], own_sphere[i] - own_radius);
            box[3 + i] = std::max(box[3 + i], own_sphere[i] + own_radius);
        }
    }
    const uint32_t item_index = static_cast<uint32_t>(out.items.size());
    out.items.push_back(record);
    if (sp.trim)
        sp.casters.push_back({cx, cy, z, r, sphere[1], record.owner, mask, static_cast<uint32_t>(out.draws.size()),
                              static_cast<uint32_t>(ranges.size())});

    for (int k = 0; k < sp.count; k++) {
        if (!(mask & (1 << k)))
            continue;
        for (const Scene::ShadowPass::ShadowRange &range : ranges) {
            ZrGpuShadowDraw draw = {};
            draw.item = item_index;
            draw.cascade = static_cast<uint32_t>(k);
            draw.alpha_test = range.alpha_test;
            draw.alpha_ref = range.alpha_ref;
            std::memcpy(draw.window, range.window, sizeof(draw.window));
            draw.scroll[0] = item->uv_scroll[0];
            draw.scroll[1] = item->uv_scroll[1];
            zr_shadow::Draw d;
            d.layer = static_cast<uint32_t>(k);
            d.first_index = range.first;
            d.count = range.count;
            d.base_vertex = static_cast<int32_t>(sb->base_vertex);
            d.record = static_cast<uint32_t>(out.records.size());
            d.alpha_image = range.image;
            d.sampler = range.sampler;
            out.records.push_back(draw);
            out.draws.push_back(d);
        }
    }
}

namespace {

/* The box around a rigid block in the light's axes, from the corners of its own box. */
void light_box(const Scene::ShadowPass &sp, const Block &block, const ZrDrawItem &item, float *x_min, float *x_max,
               float *y_min, float *y_max, float *z_min, float *z_max) {
    const float *world = item.world_matrix ? item.world_matrix : item.part_matrix;
    *x_min = *y_min = *z_min = FLT_MAX;
    *x_max = *y_max = *z_max = -FLT_MAX;
    for (int corner = 0; corner < 8; corner++) {
        const float px = (corner & 1) ? block.local_max[0] : block.local_min[0];
        const float py = (corner & 2) ? block.local_max[1] : block.local_min[1];
        const float pz = (corner & 4) ? block.local_max[2] : block.local_min[2];
        float w[3];
        if (world) {
            w[0] = world[0] * px + world[4] * py + world[8] * pz + world[12];
            w[1] = world[1] * px + world[5] * py + world[9] * pz + world[13];
            w[2] = world[2] * px + world[6] * py + world[10] * pz + world[14];
        } else {
            w[0] = px;
            w[1] = py;
            w[2] = pz;
        }
        const float lx = dot3f(w, sp.right);
        const float ly = dot3f(w, sp.up);
        const float lz = dot3f(w, sp.forward);
        *x_min = std::min(*x_min, lx);
        *x_max = std::max(*x_max, lx);
        *y_min = std::min(*y_min, ly);
        *y_max = std::max(*y_max, ly);
        *z_min = std::min(*z_min, lz);
        *z_max = std::max(*z_max, lz);
    }
}

/* Whether a shadow can fall on a rigid block: along the light it stands behind a caster of a cascade. */
bool shadow_may_fall(const Scene &scene, const Block &block, const ZrDrawItem &item) {
    const Scene::ShadowPass &sp = scene.shadow;
    float x_min, x_max, y_min, y_max, z_min, z_max;
    light_box(sp, block, item, &x_min, &x_max, &y_min, &y_max, &z_min, &z_max);
    for (int k = 0; k < sp.count; k++) {
        const Scene::ShadowPass::Cascade &c = sp.cascade[k];
        const float pad = sp.side_reach[k];
        if (c.has_casters && x_max >= c.caster_min_x - pad && x_min <= c.caster_max_x + pad &&
            y_max >= c.caster_min_y - pad && y_min <= c.caster_max_y + pad && z_max >= c.caster_min_z - pad)
            return true;
    }
    return false;
}

void record_shadow_receiver(ZrFrame *f, Scene &scene, ZrModel *model, const Block &block, const ZrDrawItem &item) {
    Scene::ShadowPass &sp = scene.shadow;
    if (!sp.active || !sp.out || sp.out->draws.empty())
        return;
    if (item.key != 0 && !sp.receiver_seen.insert(item.key).second)
        return;
    const float *world = item.world_matrix ? item.world_matrix : item.part_matrix;
    float bx_min, bx_max, by_min, by_max, bz_min, bz_max;
    light_box(sp, block, item, &bx_min, &bx_max, &by_min, &by_max, &bz_min, &bz_max);
    zr_shadow::Frame &out = *sp.out;
    const float inv_size = out.size > 0 ? 1.0f / static_cast<float>(out.size) : 0.0f;
    int mask = 0;
    for (int k = 0; k < sp.count; k++) {
        const Scene::ShadowPass::Cascade &c = sp.cascade[k];
        if (!c.has_casters)
            continue;
        const float pad = 24.0f * (2.0f * c.radius * inv_size);
        if (bx_max < c.caster_min_x - pad || bx_min > c.caster_max_x + pad ||
            by_max < c.caster_min_y - pad || by_min > c.caster_max_y + pad)
            continue;
        if (bz_max < c.caster_min_z || bz_min > c.z + c.radius)
            continue;
        mask |= 1 << k;
    }
    if (!mask)
        return;

    const ZrModel::ShadowBlock *sb = nullptr;
    const BoundSet *bound = nullptr;
    bool bound_looked = false;
    auto &ranges = sp.scratch_ranges;
    ranges.clear();
    uint32_t range_material = kNone; /* the material of the range before, whose image and test are known */
    for (uint32_t r = 0; r < block.info.run_count; r++) {
        const Run &run = model->runs[block.info.first_run + r];
        const ZrState &run_state =
            (item.material_states && run.material < item.material_count) ? item.material_states[run.material] : item.state;
        if (!run_state.depth_write || run_state.alpha_test == ZR_ATEST_NEVER)
            continue;
        const bool run_tested = run_state.alpha_test != ZR_ATEST_ALWAYS;
        if (run_state.blend != ZR_BLEND_NONE && !run_tested)
            continue;
        if (!sb) {
            sb = shadow_block(f, scene, model, item.block);
            if (!sb)
                return;
        }
        const uint32_t count = sb->run_count[r];
        if (count == 0)
            continue;
        /* A strip of the same material and state has the range's image, test and window: nothing to look up again. */
        if (!ranges.empty() && !item.material_states && (run.material == range_material || !run_tested)) {
            const uint32_t next = sb->first_index + sb->run_first[r];
            if (ranges.back().first + ranges.back().count == next) {
                ranges.back().count += count;
            } else {
                Scene::ShadowPass::ShadowRange more = ranges.back();
                more.first = next;
                more.count = count;
                ranges.push_back(more);
            }
            continue;
        }
        range_material = run.material;
        /* The cut-outs of a texture animation follow its frame. */
        const uint32_t shown = shown_material(model, run.material, scene.logic);
        const Material &material = model->materials[shown];
        ZrImage *image = nullptr;
        float map[4] = {1.0f, 0.0f, 1.0f, 0.0f};
        int sampler = 0;
        if (run_tested && item.texture_set && !(item.flags & ZR_ITEM_STATE_TEXTURE) && material.texture.mode != 0 &&
            material.texture.alpha_from_texture) {
            if (!bound_looked) {
                bound = bound_set(model, item.texture_set);
                bound_looked = true;
            }
            if (bound) {
                const uint32_t index = bound->images[shown * 2ull];
                image = index != kNone ? zr_texture_set_image(item.texture_set, index) : nullptr;
                if (image) {
                    ZrState state = run_state;
                    window_state(material.texture, image, state, map);
                    sampler = (state.filter_linear ? ZR_SAMPLER_LINEAR : 0) | (state.clamp_u ? ZR_SAMPLER_CLAMP_U : 0) |
                              (state.clamp_v ? ZR_SAMPLER_CLAMP_V : 0);
                }
            }
        }
        const uint8_t range_atest = image ? run_state.alpha_test : ZR_ATEST_ALWAYS;
        const uint8_t range_aref = image ? run_state.alpha_ref : 0;
        const uint32_t first = sb->first_index + sb->run_first[r];
        if (!ranges.empty() && ranges.back().first + ranges.back().count == first && ranges.back().image == image &&
            ranges.back().alpha_test == range_atest && ranges.back().alpha_ref == range_aref &&
            (!image || (ranges.back().sampler == sampler && std::memcmp(ranges.back().window, map, sizeof(map)) == 0))) {
            ranges.back().count += count;
            continue;
        }
        ranges.push_back(Scene::ShadowPass::ShadowRange{
            first, count, image, sampler, range_atest, range_aref, {map[0], map[1], map[2], map[3]}});
    }
    if (ranges.empty())
        return;

    ZrGpuShadowItem record = {};
    if (world) {
        std::memcpy(record.matrix, world, sizeof(record.matrix));
    } else {
        for (int k = 0; k < 4; k++)
            record.matrix[k * 5] = 1.0f;
    }
    const uint32_t item_index = static_cast<uint32_t>(out.items.size());
    out.items.push_back(record);

    for (int k = 0; k < sp.count; k++) {
        if (!(mask & (1 << k)))
            continue;
        for (const Scene::ShadowPass::ShadowRange &range : ranges) {
            ZrGpuShadowDraw draw = {};
            draw.item = item_index;
            draw.cascade = static_cast<uint32_t>(k);
            draw.alpha_test = range.alpha_test;
            draw.alpha_ref = range.alpha_ref;
            std::memcpy(draw.window, range.window, sizeof(draw.window));
            draw.scroll[0] = item.uv_scroll[0];
            draw.scroll[1] = item.uv_scroll[1];
            zr_shadow::Draw d;
            d.layer = static_cast<uint32_t>(k);
            d.first_index = range.first;
            d.count = range.count;
            d.base_vertex = static_cast<int32_t>(sb->base_vertex);
            d.record = static_cast<uint32_t>(out.records.size());
            d.alpha_image = range.image;
            d.sampler = range.sampler;
            out.records.push_back(draw);
            out.receiver_draws.push_back(d);
        }
    }
}

} // namespace

namespace {

/* Leaves a caster out of the cascades in which its shadow is never looked up. A point takes the first cascade that holds
 * it (shadow_cover of lighting.wgsl). Along the light a shadow stays within the caster's outline, and it ends a little
 * below the ground the object stands on (ZrGpuShadowReceive.floors), so when an earlier cascade holds the outline and all
 * of that length no point in the shadow asks a later one. */
void trim_casters(const Scene &scene, Scene::ShadowPass &sp, zr_shadow::Frame &out) {
    const ZrGpuShadowReceive &receive = out.receive;
    /* What the filter and the normal's offset reach beside a point, in texels of the coarsest grid a cascade may get. */
    const float texels = 16.0f * std::max(static_cast<float>(scene.shadow_size) / 2048.0f, 1.0f) * 2.0f /
                         static_cast<float>(out.size);
    const float fall = std::max(std::fabs(sp.forward[1]), 0.02f);
    std::vector<zr_shadow::Draw> kept;
    kept.reserve(out.draws.size());
    for (const Scene::ShadowPass::Caster &s : sp.casters) {
        int mask = s.mask;
        if (s.owner >= 1 && s.owner <= ZR_GPU_SHADOW_FLOORS) {
            const float r = s.r * 1.2f; /* a limb may leave the game's sphere */
            const float drop = std::max((s.height - receive.floors[s.owner - 1]) * receive.up, 0.0f) + r +
                               receive.fade[2] + receive.fade[3];
            for (int k = 1; k < sp.count; k++) {
                for (int j = 0; j < k && (mask & (1 << k)); j++) {
                    const Scene::ShadowPass::Cascade &c = sp.cascade[j];
                    const float pad = texels * (c.radius + sp.cascade[k].radius);
                    const float room = c.radius - r - pad;
                    if ((s.mask & (1 << j)) && std::fabs(s.x - c.x) <= room && std::fabs(s.y - c.y) <= room &&
                        s.z + r + (drop + pad) / fall + pad <= c.z + c.radius)
                        mask &= ~(1 << k);
                }
            }
        }
        size_t at = s.first;
        for (int k = 0; k < sp.count; k++) {
            if (!(s.mask & (1 << k)))
                continue;
            if (mask & (1 << k)) {
                kept.insert(kept.end(), out.draws.begin() + static_cast<std::ptrdiff_t>(at),
                            out.draws.begin() + static_cast<std::ptrdiff_t>(at + s.ranges));
                sp.cascade[k].take(s.x, s.y, s.z, s.r);
            }
            at += s.ranges;
        }
    }
    out.draws.swap(kept);
}

/* The part of the light's plane a layer covers: its centre, half its side, and the texels a whole cascade would have. */
struct ShadowWindow {
    float x = 0, y = 0, half = 0, density = 0;
    float whole_x = 0, whole_y = 0; /* the whole cascade's centre on the same grid */
};

ShadowWindow place_window(const Scene::ShadowPass::Cascade &c, float side, float finest, float world_pad, float &held) {
    ShadowWindow w{c.x, c.y, c.radius, side, c.x, c.y};
    if (!c.has_casters)
        return w;
    for (float density = finest; density > side; density *= 0.5f) {
        const float texel = 2.0f * c.radius / density, pad = 40.0f * texel + world_pad;
        const float x0 = std::max(c.caster_min_x - pad, c.x - c.radius), x1 = std::min(c.caster_max_x + pad, c.x + c.radius);
        const float y0 = std::max(c.caster_min_y - pad, c.y - c.radius), y1 = std::min(c.caster_max_y + pad, c.y + c.radius);
        /* A finer grid is taken up again only with a tenth to spare, so that it does not flicker. */
        const float room = (side - 64.0f) * (held >= density ? 1.0f : 0.9f) * texel;
        if (std::max(x1 - x0, y1 - y0) > room)
            continue;
        /* In whole steps of 64 texels on the grid of the density, so that a moving window moves no texel. */
        const float step = 64.0f * texel, free = c.radius - 0.5f * side * texel;
        const float bx = std::floor(c.x / texel) * texel, by = std::floor(c.y / texel) * texel;
        w.half = 0.5f * side * texel;
        w.x = bx + std::clamp(std::round((0.5f * (x0 + x1) - bx) / step) * step, -free, free);
        w.y = by + std::clamp(std::round((0.5f * (y0 + y1) - by) / step) * step, -free, free);
        w.density = density;
        w.whole_x = bx;
        w.whole_y = by;
        break;
    }
    if (w.density == side) {
        const float texel = 2.0f * c.radius / side;
        w.x = std::floor(c.x / texel) * texel;
        w.y = std::floor(c.y / texel) * texel;
    }
    held = w.density;
    return w;
}

/* Where shadows can be, across the light (ZrGpuShadowReceive.reach and cells): the casters' spheres and what their shadows
 * reach beside them. A pixel elsewhere, as most of a floor between its characters, looks up nothing. */
void shadow_cells(const Scene::ShadowPass &sp, ZrGpuShadowReceive &receive) {
    float side = 0.0f, low[2] = {FLT_MAX, FLT_MAX}, high[2] = {-FLT_MAX, -FLT_MAX};
    for (int k = 0; k < sp.count; k++)
        if (sp.cascade[k].has_casters)
            side = std::max(side, sp.side_reach[k]);
    for (const Scene::ShadowPass::Caster &c : sp.casters) {
        const float r = c.r + side;
        low[0] = std::min(low[0], c.x - r);
        low[1] = std::min(low[1], c.y - r);
        high[0] = std::max(high[0], c.x + r);
        high[1] = std::max(high[1], c.y + r);
    }
    std::memset(receive.cells, 0, sizeof(receive.cells));
    const int cells = ZR_GPU_SHADOW_CELLS;
    float scale[2] = {};
    for (int i = 0; i < 2; i++) {
        const float *axis = i == 0 ? sp.right : sp.up;
        const float half = 0.5f * (high[i] - low[i]);
        for (int j = 0; j < 3; j++)
            receive.reach[i][j] = low[i] < high[i] ? axis[j] / half : 0.0f;
        receive.reach[i][3] = low[i] < high[i] ? -0.5f * (high[i] + low[i]) / half : 2.0f; /* nothing casts */
        scale[i] = low[i] < high[i] ? static_cast<float>(cells) / (high[i] - low[i]) : 0.0f;
    }
    for (const Scene::ShadowPass::Caster &c : sp.casters) {
        const float r = c.r + side;
        /* A cell more on each side for the rounding of the shader's own. */
        const int first = std::clamp(static_cast<int>((c.y - r - low[1]) * scale[1]) - 1, 0, cells - 1);
        const int last = std::clamp(static_cast<int>((c.y + r - low[1]) * scale[1]) + 1, 0, cells - 1);
        for (int row = first; row <= last; row++) {
            /* The nearest the row comes to the sphere's centre, and how wide the sphere is there. */
            const float a = low[1] + static_cast<float>(row) / scale[1], b = a + 1.0f / scale[1];
            const float gap = c.y < a ? a - c.y : c.y > b ? c.y - b : 0.0f;
            const float wide = std::sqrt(std::max(r * r - gap * gap, 0.0f));
            const int from = std::clamp(static_cast<int>((c.x - wide - low[0]) * scale[0]) - 1, 0, cells - 1);
            const int to = std::clamp(static_cast<int>((c.x + wide - low[0]) * scale[0]) + 1, 0, cells - 1);
            for (int column = from; column <= to; column++)
                receive.cells[row][column / 32] |= 1u << (column % 32);
        }
    }
}

/* The windows of the frame's cascades, in the small size or, while that is too coarse for one of them, in the wide one.
 * Called with shadow_smooth's mutex held. */
void choose_windows(const Scene &scene, const Scene::ShadowPass &sp, zr_shadow::Frame &out, ShadowWindow *windows) {
    const float finest = static_cast<float>(scene.shadow_size), pad = 0.1f * scene.shadow_scale;
    const int small = std::min(shadow_window().small, scene.shadow_size), wide = std::min(shadow_window().wide, scene.shadow_size);
    bool coarse = false;
    float density[zr_shadow::kCascades];
    std::copy(std::begin(shadow_smooth.density), std::end(shadow_smooth.density), density);
    for (int k = 0; k < sp.count; k++) {
        windows[k] = place_window(sp.cascade[k], static_cast<float>(small), finest, pad, density[k]);
        coarse = coarse || (sp.cascade[k].has_casters && windows[k].density < std::min(finest, kShadowWindowLeast) &&
                            2.0f * windows[k].half / static_cast<float>(small) > kShadowWindowTexel * scene.shadow_scale);
    }
    shadow_smooth.wide_left = coarse ? kShadowWideFrames : std::max(shadow_smooth.wide_left - 1, 0);
    out.size = shadow_smooth.wide_left > 0 ? wide : small;
    for (int k = 0; k < sp.count && out.size != small; k++)
        windows[k] = place_window(sp.cascade[k], static_cast<float>(wide), finest, pad, shadow_smooth.density[k]);
    if (out.size == small)
        std::copy(std::begin(density), std::end(density), shadow_smooth.density);
}

} // namespace

void zr_scene_shadow_end(ZrFrame *f) {
    Scene &scene = *scene_of(f);
    Scene::ShadowPass &sp = scene.shadow;
    if (!sp.open)
        return;
    sp.open = false;
    zr_shadow::Frame &out = *sp.out;
    ZrGpuShadowReceive &receive = out.receive;
    /* The ground of each object (zr_gpu.h, ZrGpuShadowReceive.floors): the lowest point of the
     * spheres of its casting blocks. The original's shadows lie on the ground the object stands on
     * or are flattened onto the plane of its feet, never on a surface below it: a character high on
     * a ladder or on a walkway over a lower floor threw no shadow on the floor far below, as a
     * shadow map does along the light. A receiver more than a metre (times the world's shadow
     * scale) below its caster's ground keeps less of the shadow, and none half a metre lower. */
    const float up = sp.direction[1] >= 0.0f ? 1.0f : -1.0f;
    for (size_t n = 0; n < ZR_GPU_SHADOW_FLOORS; n++)
        receive.floors[n] = n < sp.owner_bounds.size()
                                ? (up > 0.0f ? sp.owner_bounds[n][1] : sp.owner_bounds[n][4])
                                : -up * 1e30f;
    receive.up = up;
    receive.fade[2] = kShadowFloorMargin * scene.shadow_scale;
    receive.fade[3] = kShadowFloorFade * scene.shadow_scale;
    if (sp.trim)
        trim_casters(scene, sp, out);
    ShadowWindow windows[zr_shadow::kCascades];
    if (out.windowed) {
        std::lock_guard<std::mutex> held(shadow_smooth.mutex);
        choose_windows(scene, sp, out, windows);
    } else {
        for (int k = 0; k < sp.count; k++)
            windows[k] = ShadowWindow{sp.cascade[k].x, sp.cascade[k].y, sp.cascade[k].radius, static_cast<float>(out.size),
                                      sp.cascade[k].x, sp.cascade[k].y};
    }
    const float size = static_cast<float>(out.size);
    for (int k = 0; k < sp.count; k++) {
        const Scene::ShadowPass::Cascade &c = sp.cascade[k];
        const ShadowWindow &w = windows[k];
        /* From the nearest caster (no farther than the reach) to the far side of the cascade. */
        const float near_side = std::max(c.nearest, c.z - c.radius - sp.reach);
        const float far_side = c.z + c.radius;
        const float depth = std::max(far_side - near_side, 1e-3f);
        float *m = receive.matrix[k];
        for (int i = 0; i < 3; i++) {
            m[i * 4 + 0] = sp.right[i] / w.half;
            m[i * 4 + 1] = sp.up[i] / w.half;
            m[i * 4 + 2] = sp.forward[i] / depth;
            m[i * 4 + 3] = 0.0f;
        }
        m[12] = -w.x / w.half;
        m[13] = -w.y / w.half;
        m[14] = -near_side / depth;
        m[15] = 1.0f;
        const float texel = 2.0f * w.half / size;
        receive.texel[k][0] = texel;
        receive.texel[k][1] = kShadowNormalOffset;
        receive.texel[k][2] = kShadowDepthBias * texel / depth;
        receive.texel[k][3] = scene.shadow_softness * kShadowSoftTexels * w.density / kShadowSoftSize;
        receive.window[k][0] = 0.5f + 0.5f * (w.whole_x - w.x) / w.half;
        receive.window[k][1] = 0.5f - 0.5f * (w.whole_y - w.y) / w.half;
        receive.window[k][2] = !out.windowed || (c.has_casters && w.half == c.radius) ? 0.0f
                               : c.has_casters                                       ? 0.5f * c.radius / w.half
                                                                                     : -1.0f;
        receive.window[k][3] = w.density;
        if (out.windowed && c.has_casters) {
            const float pad = 8.0f + 0.1f * scene.shadow_scale / texel;
            const auto place = [&](float v) { return static_cast<int>(std::clamp(v, 0.0f, size)); };
            const auto across = [&](float x) { return (0.5f + 0.5f * (x - w.x) / w.half) * size; };
            const auto down = [&](float y) { return (0.5f - 0.5f * (y - w.y) / w.half) * size; };
            int *rect = out.rect[k];
            rect[0] = std::min(place(across(c.caster_min_x) - pad), out.size - 1);
            rect[1] = std::min(place(down(c.caster_max_y) - pad), out.size - 1);
            rect[2] = std::max(place(across(c.caster_max_x) + pad + 1.0f) - rect[0], 1);
            rect[3] = std::max(place(down(c.caster_min_y) + pad + 1.0f) - rect[1], 1);
        }
    }
    /* What the shadows of a cascade reach beside their casters' outline: the filter, the normal's offset, and a tenth of a
     * metre for limbs that leave the game's spheres. */
    for (int k = 0; k < sp.count; k++)
        sp.side_reach[k] = receive.texel[k][0] * (2.25f * receive.texel[k][3] + 5.0f) + 0.1f * scene.shadow_scale;
    static const bool looks = zr_phone_way("ZOHAR_SHADOW_REACH");
    std::memset(receive.cells, 0xFF, sizeof(receive.cells));
    if (looks && sp.trim)
        shadow_cells(sp, receive);
    for (int i = 0; i < 3; i++) {
        receive.direction[i] = sp.direction[i];
        receive.view[i] = sp.view[i];
    }
    receive.view[3] = sp.view[3];
    receive.fade[0] = sp.distance * (1.0f - kShadowFade);
    receive.fade[1] = sp.distance;
    receive.darkness = std::min(kShadowDarkness * scene.shadow_strength, 1.0f);
    receive.cascades = static_cast<float>(sp.count);
    receive.size = size;
    out.cascades = sp.count;
    sp.active = true;
}

int zr_scene_vertex_stage_card(ZrContext *c) {
    zr_vstage::Context *vc = c ? zr_frame_vstage_context(c) : nullptr;
    return vc ? zr_vstage::card_state(vc).load() : -1;
}

void zr_scene_vertex_stage_compare(ZrVertexStageCompare *out) {
    zr_vstage::compare_totals(out);
}

uint64_t zr_scene_inherited_state_draws(void) {
    return zr_vstage::inherited_state_draws.load();
}
