/* A model of the texture area of the console's graphics memory, for conversion use.
 *
 * The game uploads every texture sheet as 32-bit pixels and then samples the same memory
 * as 8-bit indexed, 4-bit indexed or 32-bit textures. Each pixel format arranges its pixels
 * differently inside the 8 KiB pages, the 256-byte blocks and the 64-byte columns of the
 * memory, so the pictures can only be recovered by writing the uploads into a model of the
 * memory and reading them back in the format the drawing code asked for. */
#ifndef ZOHAR_ZGC_GSMEM_H
#define ZOHAR_ZGC_GSMEM_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace zgc {

/* Where a pixel lives: the 32-bit word counted from the buffer base, and the bit of that
 * word where the pixel starts (always 0 for 32-bit pixels). */
struct TexelPlace {
    uint32_t word;
    uint32_t shift;
};

/* The arrangement of each format. buffer_width is in 64-pixel units, as in the registers.
 * The indexed formats have pages 128 pixels wide and so use half as many pages per row. */
TexelPlace place_ct32(uint32_t buffer_width, uint32_t x, uint32_t y);
TexelPlace place_t8(uint32_t buffer_width, uint32_t x, uint32_t y);
TexelPlace place_t4(uint32_t buffer_width, uint32_t x, uint32_t y);

class TextureMemory {
  public:
    static constexpr size_t kTextureAreaWords = 131072; /* 512 KiB, the game's texture area */
    static constexpr uint32_t kWordsPerBlock = 64;

    explicit TextureMemory(size_t word_count = kTextureAreaWords);

    void clear();
    /* Clears only the listed 64-word blocks. */
    void clear_blocks(const uint32_t *blocks, size_t count);
    size_t word_count() const { return words_.size(); }
    const uint32_t *words() const { return words_.data(); }
    uint32_t *words() { return words_.data(); }

    /* Writes a rectangle the way a 32-bit transfer to the block base_word_offset / 64 does, with
     * the transfer position at the origin. Returns false, writing only the part that fits,
     * when the rectangle reaches outside the memory or the offset is not a block boundary. */
    bool write_rect_ct32(uint32_t base_word_offset, uint32_t buffer_width, uint32_t width, uint32_t height,
                         const uint32_t *pixels);
    /* Same as write_rect_ct32, marking each written block in written (sized word_count / 64)
     * and appending newly dirtied block indices to dirty_blocks when non-null. */
    bool write_rect_ct32(uint32_t base_word_offset, uint32_t buffer_width, uint32_t width, uint32_t height,
                         const uint32_t *pixels, uint8_t *written, std::vector<uint32_t> *dirty_blocks);
    /* Writes an 8-bit or 4-bit indexed rectangle at tbp_block (origin 0, 0), optionally marking
     * written blocks. Stops and returns false on the first pixel outside the memory. */
    bool write_rect_t8(uint32_t tbp_block, uint32_t tbw, uint32_t width, uint32_t height, const uint8_t *pixels,
                       uint8_t *written = nullptr, std::vector<uint32_t> *dirty_blocks = nullptr);
    bool write_rect_t4(uint32_t tbp_block, uint32_t tbw, uint32_t width, uint32_t height, const uint8_t *pixels,
                       uint8_t *written = nullptr, std::vector<uint32_t> *dirty_blocks = nullptr);

    /* Read a window in one format. The base is in blocks from the start of the area. The
     * output is row by row, w * h elements. Pixels outside the memory read as zero and make
     * the result false. */
    bool read_ct32(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                   uint32_t *out) const;
    bool read_t8(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *out) const;
    bool read_t4(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *out) const;

    /* Direct-to-RGBA window reads, avoiding intermediate index/pixel buffers. */
    bool read_ct32_rgba(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        uint8_t *rgba) const;
    bool read_t8_rgba(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                      const uint32_t palette[256], uint8_t *rgba) const;
    bool read_t4_rgba(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                      const uint32_t palette[256], uint8_t *rgba) const;

    /* Reads a palette stored as 32-bit colors in the CSM1 order: 256 colors in a 16 x 16
     * area where index i sits at position i with bits 3 and 4 swapped, or 16 colors in an
     * 8 x 2 area in plain order. Entries past the palette size are set to zero. */
    bool read_palette(uint32_t cbp_block, bool four_bit, uint32_t out[256]) const;

  private:
    std::vector<uint32_t> words_;
};

/* Position of palette index i inside the 16 x 16 palette area. */
inline uint32_t csm1_position(uint32_t i) {
    return (i & 0xE7u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
}

/* Turns indices into bytes R, G, B, A through a palette of colors in the memory's own
 * form (red in the low byte). Alpha stays on the original scale where 128 is opaque. */
void decode_indexed(const uint8_t *indices, size_t count, const uint32_t palette[256], uint8_t *rgba);
/* The same for 32-bit pixels. */
void decode_ct32(const uint32_t *pixels, size_t count, uint8_t *rgba);
/* Rescales alpha in place from the 0..128 scale to 0..255, clamped. */
void alpha_to_full_scale(uint8_t *rgba, size_t count);

} // namespace zgc

#endif
