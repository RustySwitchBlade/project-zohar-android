/* DDS container parser, validator and CPU block decoder (BC1-BC5, BC7 and uncompressed UNORM
 * formats) for texture replacement (zr_replace.cpp, zr_frame.cpp). */
#ifndef ZOHAR_ZR_DDS_H
#define ZOHAR_ZR_DDS_H

#include "zohar/zr_gpu.h"

#include <cstddef>
#include <cstdint>

namespace zr_dds {

enum class Format {
    Unknown = 0,
    BC1,
    BC2,
    BC3,
    BC4,
    BC5,
    BC7,
    RGBA8,
    BGRA8,
    RGBX8,
    BGRX8,
    RGB8,
    BGR8,
    RG8,
    L8A8,
    R8,
};

struct Info {
    int width = 0;
    int height = 0;
    int mip_count = 0;
    Format format = Format::Unknown;
    bool srgb = false;
    size_t data_offset = 0;
    size_t data_size = 0;
};

/* True when data begins with the 4-byte "DDS " signature. */
bool is_dds(const void *data, size_t size);

bool is_compressed(Format f);
/* True for color formats accepted as diffuse texture replacements (excludes 1- and 2-channel data formats). */
bool is_diffuse_format(Format f);
/* Maps a DDS format to its ZR_GPU_FORMAT_ (BC1..BC7 for compressed formats, RGBA8 for uncompressed). */
int gpu_format(Format f);
/* Bytes per 4x4 block (8 for BC1/BC4, 16 for BC2/BC3/BC5/BC7, 0 for uncompressed). */
uint32_t block_bytes(Format f);
uint32_t gpu_block_bytes(int gpu_fmt);
/* Byte size of mip level `level` of a width x height image in format f. */
size_t mip_size(Format f, int width, int height, int level);

/* Parses and validates a DDS file in memory (2D single-slice texture, supported UNORM/sRGB format,
 * side <= max_side, non-truncated mip chain). On failure writes a human-readable reason into why. */
bool parse(const void *data, size_t size, int max_side, Info *out, char *why, size_t why_size);

/* Decodes mip level `level` from `payload` (bytes starting at info.data_offset) into tightly packed
 * RGBA8 pixels (max(w>>level,1) * max(h>>level,1) * 4 bytes). When reconstruct_normal_z is true,
 * two-channel formats (BC5, RG8) reconstruct B = sqrt(max(1 - x^2 - y^2, 0)). */
bool decode_level_rgba(const Info &info, const uint8_t *payload, int level, bool reconstruct_normal_z,
                       uint8_t *rgba_out);

/* Decodes mip level `level` from `payload` into tightly packed 1-channel R8 bytes
 * (max(w>>level,1) * max(h>>level,1) bytes), avoiding 4x RGBA expansion for scalar PBR maps. */
bool decode_level_r8(const Info &info, const uint8_t *payload, int level, uint8_t *r8_out);

/* Decodes a single level of tightly packed BC1..BC7 blocks into width x height RGBA8 pixels. */
bool decode_bc_to_rgba(int gpu_fmt, int width, int height, const uint8_t *blocks, bool reconstruct_normal_z,
                       uint8_t *rgba_out);

/* Decodes a single level of tightly packed BC4 blocks into width x height 1-channel R8 bytes. */
bool decode_bc4_to_r8(int width, int height, const uint8_t *blocks, uint8_t *r8_out);

/* Decodes a single level of tightly packed BC5 blocks into width x height 2-channel RG8 bytes. */
bool decode_bc5_to_rg8(int width, int height, const uint8_t *blocks, uint8_t *rg8_out);

} // namespace zr_dds

#endif
