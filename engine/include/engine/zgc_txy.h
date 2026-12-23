/* The texture file of Episode II and III ("txy"): one texture set per layer of a model, each a list of
 * uploads of 32-bit pixels that fill the texture area in bands, and a table of records that
 * name the textures inside the uploaded area.
 *
 *   +0x00 char[4] "txy\0"   +0x04 set count   +0x08 file size   +0x0c flags
 *   +0x10 u32[32] offset of each set
 *   a set: +0x14 upload record count (1 to 8), +0x18 texture record count,
 *          +0x20 eight slots of upload records, +0x120 the texture records
 *   an upload record, 0x20 bytes: +0x00 data offset, +0x04 u16 destination block,
 *          +0x08 s16 width, +0x0c s16 height, +0x14 size of the data in quadwords
 *   upload data: 0x20 bytes of transfer header, then width * height pixels of 4 bytes
 *   a texture record, 0x60 bytes: +0x00 base block, +0x04 pixel format, +0x08 width,
 *          +0x0c height, +0x18 palette block, +0x2c width of the sheet in pixels of the
 *          format, +0x30 the set that holds the pixels, +0x34 mipmap level, +0x40 name
 * Blocks count from the start of the texture area.
 *
 * Both games' converters read their texture files with this reader (games/x2/convert/x2_txy.h names
 * it for Episode II). */
#ifndef ZOHAR_ZGC_TXY_H
#define ZOHAR_ZGC_TXY_H

#include "engine/zgc_pxy_twin.h"
#include "engine/zgc_texture_twin.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zgc {

struct TxyUpload {
    uint32_t data_offset = 0; /* of the transfer header in the file */
    uint32_t block = 0;       /* destination */
    uint32_t width = 0, height = 0;
};

struct TxyTexture {
    uint32_t base_block = 0, pixel_format = 0, width = 0, height = 0;
    uint32_t palette_block = 0, sheet_width = 0, set = 0;
    int32_t mip_level = 0; /* 0 plain, -1 the base picture of a mipmapped texture, 1 and up its levels */
    std::string name;
};

struct TxySet {
    std::vector<TxyUpload> uploads;
    std::vector<TxyTexture> textures;
};

class TxyFile {
  public:
    /* Reads the tables of a whole file. False with error() when it is not a sound texture file. */
    bool parse(const uint8_t *data, size_t size);
    const std::vector<TxySet> &sets() const { return sets_; }
    const std::string &error() const { return error_; }

  private:
    bool fail(const std::string &text);
    std::vector<TxySet> sets_;
    std::string error_;
};

/* True when the bytes start like a texture file that says it is size bytes or fewer long.
 * length receives the size the file states. */
bool is_txy(const uint8_t *data, size_t size, size_t &length);

/* The content key of one set of a texture file: XXH3-128 over the 16 bytes of the file's own
 * content key followed by the set's index as four little-endian bytes. The run time computes
 * the same from the bytes the game loaded. */
void txy_set_key(const uint8_t *data, size_t size, uint32_t set, uint8_t key[16]);
/* Same as txy_set_key, using a precomputed XXH3-128 content key of the texture file. */
void txy_set_key_from_file_key(const uint8_t file_key[16], uint32_t set, uint8_t key[16]);

/* One set of a texture file with its uploads performed. */
class TxySetSource : public zgc::TextureSetSource {
  public:
    bool load(const TxyFile &file, const uint8_t *data, size_t size, uint32_t set, std::string &error,
              const uint8_t *file_key = nullptr);

  private:
    std::vector<uint32_t> scratch_pixels_;
};

/* The levels a model asks of a texture (engine/zgc_pxy_twin.h). */
using TxyLevelRequest = TextureLevelRequest;

/* The windows of the textures of a set, sorted: one per texture record of the set that is not
 * a smaller mipmap level, as far as the set's uploads cover it. The base and the palette are
 * the record's blocks, the buffer width is the sheet's, the rectangle starts at the base.
 *
 * When levels is given, it receives per window the windows of its smaller levels. Where requests
 * (the materials of the models drawn with the file) name the window, the levels are those the
 * first request names: what the console read through MIPTBP. Otherwise the base picture of a
 * mipmapped texture (level -1) takes the records that follow it in the table, levels 1, 2 and
 * so on, read through the base's palette. The levels stop at the first that is not half the
 * size of the level above or lies outside the set's uploads. */
void txy_windows(const TxyFile &file, const TxySetSource &source, uint32_t set,
                 std::vector<zgc::TextureWindow> &windows,
                 std::vector<std::vector<zgc::TextureWindow>> *levels = nullptr,
                 const std::vector<TxyLevelRequest> *requests = nullptr);

} // namespace zgc

#endif
