/* Image replacement inside the render services: the pictures that replace the images made from the
 * twins' pixels, looked up by the game path of the twin's file and the image's index, and the dump of those images.
 * See zr_image_update_twin in zohar/zr.h. */
#ifndef ZOHAR_ZR_REPLACE_H
#define ZOHAR_ZR_REPLACE_H

#include "zohar/zfs.h"
#include "zohar/zr.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

/* Companion PBR data maps probed beside NN.png / NN.dds (NN_n, NN_r, NN_m, NN_h, plus
 * NN_orm as a packed occlusion/roughness/metallic shorthand, each as .png or .dds). */
enum ZrPbrMapKind {
    ZR_PBR_NORMAL = 0,
    ZR_PBR_ROUGHNESS = 1,
    ZR_PBR_METALLIC = 2,
    ZR_PBR_HEIGHT = 3,
    ZR_PBR_MAPS = 4,
};

/* Bitmask stored in the alpha channel of zr_replace::Picture::pbr_rmh indicating which channels
 * hold authored data (R = roughness, G = metallic, B = height). */
enum ZrPbrRmhFlag : uint8_t {
    ZR_PBR_RMH_NONE = 0,
    ZR_PBR_RMH_HAS_ROUGHNESS = 1u << 0,
    ZR_PBR_RMH_HAS_METALLIC = 1u << 1,
    ZR_PBR_RMH_HAS_HEIGHT = 1u << 2,
};

namespace zr_replace {

/* A replacement read from its PNG or DDS: the stored picture, the original's size times scale on
 * each side. For uncompressed RGBA8 replacements (gpu_format == ZR_GPU_FORMAT_RGBA8), rgba holds
 * the pixel bytes (level 0, or mip_levels levels tightly packed when mip_levels > 1) with diffuse
 * alpha on the original's scale (128 opaque). For GPU block-compressed DDS replacements
 * (gpu_format == ZR_GPU_FORMAT_BC1..BC7), compressed holds mip_levels levels of raw 4x4 BC blocks
 * and alpha_norm is true when diffuse alpha 1.0 maps to the original's 128. When a mod provides
 * only companion PBR maps over an original texture, rgba and compressed are empty (width = height = 0)
 * and normal and/or pbr_rmh are set. */
struct Picture {
    int width = 0, height = 0;
    int scale = 1;
    int gpu_format = ZR_GPU_FORMAT_RGBA8;
    int mip_levels = 1;
    int channels = 4; /* 4 for RGBA8, 2 for RG8 RMH, or 1 for transient single-channel scalar maps (_r/_m/_h) */
    uint8_t rmh_flags = 0; /* ZrPbrRmhFlag mask for packed RMH maps (allows BC5 / RG8 without alpha channel) */
    bool alpha_norm = false;
    std::vector<uint8_t> rgba;
    std::vector<uint8_t> compressed;
    /* Optional linear PBR companion maps (null when absent).
     * normal: tangent-space normal map (_n.png / _n.dds), linear RGBA8 or GPU-compressed BC
     *         without PS2 0..128 alpha remapping.
     * pbr_rmh: packed linear RGBA8 map (R = roughness, G = metallic, B = height,
     *          A = ZrPbrRmhFlag bitmask) packed from _r/_m/_orm/_h. */
    std::shared_ptr<const Picture> normal;
    std::shared_ptr<const Picture> pbr_rmh;

    bool has_pixels() const { return !rgba.empty() || !compressed.empty(); }
};

/* The replacements and the dump of one context. */
struct State;
State *create();
void destroy(State *s);
/* Where the replacements are looked up. Asks the file system once whether a mount above the game's
 * packs holds a .png or .dds file; without one no picture is ever looked up. */
void set_files(State *s, ZfsSystem *files);
/* Where every picture given to find is written once, in the folder of its twin's path, null to stop. */
void set_dump(State *s, const char *folder);
/* Whether find has anything to do: replacements to look up or a dump to write. Safe from any thread. */
bool active(const State *s);
/* Whether any mount above the game's packs holds a PBR companion map (_n, _r, _m, _orm, _h as .png or .dds).
 * Safe from any thread. */
bool has_pbr_maps(const State *s);
/* Packs optional linear RGBA8 companion maps into one linear RGBA8 texture:
 * R = roughness (from roughness's R, or orm's G when roughness is null),
 * G = metallic (from metallic's R, or orm's B when metallic is null),
 * B = height (from height's R),
 * A = ZrPbrRmhFlag bitmask (bit0=roughness, bit1=metallic, bit2=height).
 * Returns null when all inputs are null or empty. When inputs differ in size, the largest size is
 * chosen and smaller maps are sampled by nearest texel. */
std::shared_ptr<Picture> pack_pbr_rmh(const Picture *roughness, const Picture *metallic, const Picture *orm,
                                      const Picture *height);
/* The replacement of picture twin of width by height pixels (rgba on the original's scale), <path>.edit\NN.png,
 * or null; null too for a twin without a path. When companion PBR maps exist in any mounted mod,
 * probes NN_n.png, NN_r.png, NN_m.png, NN_orm.png and NN_h.png alongside it (and even when NN.png
 * is absent). Writes the picture to the dump first when there is one. A name looked up before is
 * not looked up again while a picture of it is in use or after it was found missing or refused.
 * Safe from any thread. */
std::shared_ptr<const Picture> find(State *s, int width, int height, const uint8_t *rgba, const ZrTwinImage *twin);
/* The relative folder of a twin's pictures in the layout of a mod folder, textures/<path>
 * (zmod_path_of_key): each '\' and ':' of the path a separator. */
std::filesystem::path twin_folder(const char *path);

} // namespace zr_replace

/* For the scene renderer's levels (video.mipmaps): an image whose last update took a replacement
 * gets levels made from the replacement in place of the given ones. True when it had one. */
bool zr_image_replaced_levels(ZrImage *image, int alpha_reference);

#endif
