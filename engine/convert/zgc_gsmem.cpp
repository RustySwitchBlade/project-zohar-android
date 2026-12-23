#include "engine/zgc_gsmem.h"

#include <algorithm>
#include <cstring>

namespace zgc {

namespace {

/* Every page is 32 blocks of 64 words, and every block is 4 columns of 16 words.
 *
 * Blocks inside a page follow a Z-shaped recursive order. The 32-bit and 8-bit formats have
 * pages 8 blocks wide and 4 high (64 x 32 and 128 x 64 pixels), and the order starts by
 * stepping in x. The 4-bit format shares the page shape of the 16-bit formats, 4 blocks wide
 * and 8 high (128 x 128 pixels), and its order starts by stepping in y. Both orders are the interleaving of the bits of
 * the block coordinates, which is how the tables below are generated. */
struct Tables {
    uint8_t block_wide[4][8];  /* [block y][block x], pages of 8 x 4 blocks */
    uint8_t block_tall[8][4];  /* [block y][block x], pages of 4 x 8 blocks */
    uint8_t column_word[2][8]; /* word inside a column of 8 x 2 32-bit pixels */

    constexpr Tables() : block_wide(), block_tall(), column_word() {
        for (uint32_t by = 0; by < 4; by++)
            for (uint32_t bx = 0; bx < 8; bx++)
                block_wide[by][bx] = static_cast<uint8_t>((bx & 1) | ((by & 1) << 1) | ((bx & 2) << 1) |
                                                          ((by & 2) << 2) | ((bx & 4) << 2));
        for (uint32_t by = 0; by < 8; by++)
            for (uint32_t bx = 0; bx < 4; bx++)
                block_tall[by][bx] = static_cast<uint8_t>((by & 1) | ((bx & 1) << 1) | ((by & 2) << 1) |
                                                          ((bx & 2) << 2) | ((by & 4) << 2));
        /* A column holds two rows of eight 32-bit pixels. Its words run in 2 x 2 groups:
         *    0  1  4  5  8  9 12 13
         *    2  3  6  7 10 11 14 15 */
        for (uint32_t y = 0; y < 2; y++)
            for (uint32_t x = 0; x < 8; x++)
                column_word[y][x] = static_cast<uint8_t>((x & 1) | (y << 1) | ((x >> 1) << 2));
    }
};

constexpr Tables kTables;

/* The indexed formats put four rows in a column, 16 pixels wide for 8 bits and 32 wide for
 * 4 bits. A pixel's word is the one a 32-bit pixel at (x mod 8, y mod 2) would use, and the
 * pixels that share a word take its bytes or nibbles ("lanes") in turn: x / 8 picks a pair
 * of lanes and one more bit picks the lane inside the pair. In some row pairs the two
 * halves of each group of eight pixels trade places. With `lower` = the row is in the lower
 * pair of its column and `odd` = the column is an odd one of its block:
 *
 *   8 bits: the halves trade places when lower,         the lane bit is lower xor odd
 *   4 bits: the halves trade places when lower xor odd, the lane bit is lower
 *
 * The 8-bit result for an even column, as byte numbers inside the column:
 *    0  4 16 20 32 36 48 52    2  6 18 22 34 38 50 54
 *    8 12 24 28 40 44 56 60   10 14 26 30 42 46 58 62
 *   33 37 49 53  1  5 17 21   35 39 51 55  3  7 19 23
 *   41 45 57 61  9 13 25 29   43 47 59 63 11 15 27 31
 * In an odd 8-bit column the halves trade places in the upper row pair instead of the lower.
 * The 4-bit even column is the same picture in nibbles, 32 pixels wide, and its odd column
 * follows the same rule. The rule was settled against the game's own sheets: the field
 * window sheet and model textures only give unbroken pictures this way. */
TexelPlace place_in_indexed_block(uint32_t x, uint32_t y, bool four_bit) {
    uint32_t column = y >> 2;
    uint32_t lower = (y >> 1) & 1;
    uint32_t odd = column & 1;
    uint32_t trade = lower ^ odd;
    uint32_t lane_bit = lower;
    uint32_t word = kTables.column_word[y & 1][(x & 7) ^ (trade << 2)];
    uint32_t lane = ((x >> 3) << 1) | lane_bit;
    return {column * 16 + word, lane * (four_bit ? 4u : 8u)};
}

uint32_t pages_per_row_indexed(uint32_t buffer_width) {
    return std::max<uint32_t>(1, buffer_width >> 1);
}

inline void put_rgba_word(uint8_t *dst, uint32_t c) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    dst[0] = static_cast<uint8_t>(c);
    dst[1] = static_cast<uint8_t>(c >> 8);
    dst[2] = static_cast<uint8_t>(c >> 16);
    dst[3] = static_cast<uint8_t>(c >> 24);
#else
    std::memcpy(dst, &c, 4);
#endif
}

inline void mark_dirty_block(uint64_t block_idx, size_t block_count, uint8_t *written,
                             std::vector<uint32_t> *dirty_blocks) {
    if (written && block_idx < block_count && !written[block_idx]) {
        written[block_idx] = 1;
        if (dirty_blocks)
            dirty_blocks->push_back(static_cast<uint32_t>(block_idx));
    }
}

template <typename Emit>
bool read_ct32_impl(const uint32_t *words, size_t word_count, uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y,
                    uint32_t w, uint32_t h, Emit emit) {
    if (w == 0 || h == 0)
        return true;
    const uint64_t base = static_cast<uint64_t>(tbp_block) * TextureMemory::kWordsPerBlock;
    const uint64_t max_page = static_cast<uint64_t>((y + h - 1) >> 5) * tbw + ((x + w - 1) >> 6);
    const bool all_in_bounds = base <= word_count && (max_page + 1) * 2048ull <= word_count - base;
    if (all_in_bounds) {
        const uint32_t x_end = x + w;
        for (uint32_t j = 0; j < h; j++) {
            const uint32_t yy = y + j;
            const uint64_t page_row = static_cast<uint64_t>(yy >> 5) * tbw;
            const uint8_t *block_row = kTables.block_wide[(yy >> 3) & 3];
            const uint32_t col_base = ((yy >> 1) & 3) * 16;
            const uint8_t *col_words = kTables.column_word[yy & 1];
            const uint32_t row_off = (yy & 1) << 1;
            uint32_t xx = x;
            while (xx < x_end) {
                const uint32_t sub = xx & 7;
                const uint32_t span = std::min<uint32_t>(8 - sub, x_end - xx);
                const uint64_t blk_word =
                    base + ((page_row + (xx >> 6)) * 32 + block_row[(xx >> 3) & 7]) * 64 + col_base;
                const uint32_t *blk = words + blk_word;
                if (span == 8) {
                    const uint32_t *rp = blk + row_off;
                    emit(rp[0]);
                    emit(rp[1]);
                    emit(rp[4]);
                    emit(rp[5]);
                    emit(rp[8]);
                    emit(rp[9]);
                    emit(rp[12]);
                    emit(rp[13]);
                } else {
                    for (uint32_t k = 0; k < span; k++)
                        emit(blk[col_words[sub + k]]);
                }
                xx += span;
            }
        }
        return true;
    }
    bool inside = true;
    for (uint32_t j = 0; j < h; j++) {
        const uint32_t yy = y + j;
        const uint64_t page_row = static_cast<uint64_t>(yy >> 5) * tbw;
        const uint8_t *block_row = kTables.block_wide[(yy >> 3) & 3];
        const uint32_t col_base = ((yy >> 1) & 3) * 16;
        const uint8_t *col_words = kTables.column_word[yy & 1];
        for (uint32_t i = 0; i < w; i++) {
            const uint32_t xx = x + i;
            const uint64_t at =
                base + ((page_row + (xx >> 6)) * 32 + block_row[(xx >> 3) & 7]) * 64 + col_base + col_words[xx & 7];
            uint32_t value = 0;
            if (at < word_count)
                value = words[at];
            else
                inside = false;
            emit(value);
        }
    }
    return inside;
}

template <typename Emit>
bool read_t8_impl(const uint32_t *words, size_t word_count, uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y,
                  uint32_t w, uint32_t h, Emit emit) {
    if (w == 0 || h == 0)
        return true;
    const uint64_t base = static_cast<uint64_t>(tbp_block) * TextureMemory::kWordsPerBlock;
    const uint32_t ppr = pages_per_row_indexed(tbw);
    const uint64_t max_page = static_cast<uint64_t>((y + h - 1) >> 6) * ppr + ((x + w - 1) >> 7);
    const bool all_in_bounds = base <= word_count && (max_page + 1) * 2048ull <= word_count - base;
    if (all_in_bounds) {
        const uint32_t x_end = x + w;
        for (uint32_t j = 0; j < h; j++) {
            const uint32_t yy = y + j;
            const uint64_t page_row = static_cast<uint64_t>(yy >> 6) * ppr;
            const uint8_t *block_row = kTables.block_wide[(yy >> 4) & 3];
            const uint32_t y_in = yy & 15;
            const uint32_t column = y_in >> 2;
            const uint32_t lower = (y_in >> 1) & 1;
            const uint32_t trade = (lower ^ (column & 1)) << 2;
            const uint32_t col_base = column * 16;
            const uint8_t *col_words = kTables.column_word[yy & 1];
            uint8_t row_w[8];
            for (uint32_t k = 0; k < 8; k++)
                row_w[k] = col_words[k ^ trade];
            uint32_t xx = x;
            while (xx < x_end) {
                const uint32_t sub = xx & 7;
                const uint32_t span = std::min<uint32_t>(8 - sub, x_end - xx);
                const uint32_t shift = ((((xx >> 3) & 1) << 1) | lower) * 8u;
                const uint64_t blk_word =
                    base + ((page_row + (xx >> 7)) * 32 + block_row[(xx >> 4) & 7]) * 64 + col_base;
                const uint32_t *blk = words + blk_word;
                if (span == 8) {
                    emit(static_cast<uint8_t>(blk[row_w[0]] >> shift));
                    emit(static_cast<uint8_t>(blk[row_w[1]] >> shift));
                    emit(static_cast<uint8_t>(blk[row_w[2]] >> shift));
                    emit(static_cast<uint8_t>(blk[row_w[3]] >> shift));
                    emit(static_cast<uint8_t>(blk[row_w[4]] >> shift));
                    emit(static_cast<uint8_t>(blk[row_w[5]] >> shift));
                    emit(static_cast<uint8_t>(blk[row_w[6]] >> shift));
                    emit(static_cast<uint8_t>(blk[row_w[7]] >> shift));
                } else {
                    for (uint32_t k = 0; k < span; k++)
                        emit(static_cast<uint8_t>(blk[row_w[sub + k]] >> shift));
                }
                xx += span;
            }
        }
        return true;
    }
    bool inside = true;
    for (uint32_t j = 0; j < h; j++) {
        const uint32_t yy = y + j;
        const uint64_t page_row = static_cast<uint64_t>(yy >> 6) * ppr;
        const uint8_t *block_row = kTables.block_wide[(yy >> 4) & 3];
        const uint32_t y_in = yy & 15;
        const uint32_t column = y_in >> 2;
        const uint32_t lower = (y_in >> 1) & 1;
        const uint32_t trade = (lower ^ (column & 1)) << 2;
        const uint32_t col_base = column * 16;
        const uint8_t *col_words = kTables.column_word[yy & 1];
        for (uint32_t i = 0; i < w; i++) {
            const uint32_t xx = x + i;
            const uint32_t shift = ((((xx >> 3) & 1) << 1) | lower) * 8u;
            const uint64_t at = base + ((page_row + (xx >> 7)) * 32 + block_row[(xx >> 4) & 7]) * 64 + col_base +
                                col_words[(xx & 7) ^ trade];
            uint8_t value = 0;
            if (at < word_count)
                value = static_cast<uint8_t>(words[at] >> shift);
            else
                inside = false;
            emit(value);
        }
    }
    return inside;
}

template <typename Emit>
bool read_t4_impl(const uint32_t *words, size_t word_count, uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y,
                  uint32_t w, uint32_t h, Emit emit) {
    if (w == 0 || h == 0)
        return true;
    const uint64_t base = static_cast<uint64_t>(tbp_block) * TextureMemory::kWordsPerBlock;
    const uint32_t ppr = pages_per_row_indexed(tbw);
    const uint64_t max_page = static_cast<uint64_t>((y + h - 1) >> 7) * ppr + ((x + w - 1) >> 7);
    const bool all_in_bounds = base <= word_count && (max_page + 1) * 2048ull <= word_count - base;
    if (all_in_bounds) {
        const uint32_t x_end = x + w;
        for (uint32_t j = 0; j < h; j++) {
            const uint32_t yy = y + j;
            const uint64_t page_row = static_cast<uint64_t>(yy >> 7) * ppr;
            const uint8_t *block_row = kTables.block_tall[(yy >> 4) & 7];
            const uint32_t y_in = yy & 15;
            const uint32_t column = y_in >> 2;
            const uint32_t lower = (y_in >> 1) & 1;
            const uint32_t trade = (lower ^ (column & 1)) << 2;
            const uint32_t col_base = column * 16;
            const uint8_t *col_words = kTables.column_word[yy & 1];
            uint8_t row_w[8];
            for (uint32_t k = 0; k < 8; k++)
                row_w[k] = col_words[k ^ trade];
            uint32_t xx = x;
            while (xx < x_end) {
                const uint32_t sub = xx & 7;
                const uint32_t span = std::min<uint32_t>(8 - sub, x_end - xx);
                const uint32_t shift = ((((xx >> 3) & 3) << 1) | lower) * 4u;
                const uint64_t blk_word =
                    base + ((page_row + (xx >> 7)) * 32 + block_row[(xx >> 5) & 3]) * 64 + col_base;
                const uint32_t *blk = words + blk_word;
                if (span == 8) {
                    emit(static_cast<uint8_t>((blk[row_w[0]] >> shift) & 15u));
                    emit(static_cast<uint8_t>((blk[row_w[1]] >> shift) & 15u));
                    emit(static_cast<uint8_t>((blk[row_w[2]] >> shift) & 15u));
                    emit(static_cast<uint8_t>((blk[row_w[3]] >> shift) & 15u));
                    emit(static_cast<uint8_t>((blk[row_w[4]] >> shift) & 15u));
                    emit(static_cast<uint8_t>((blk[row_w[5]] >> shift) & 15u));
                    emit(static_cast<uint8_t>((blk[row_w[6]] >> shift) & 15u));
                    emit(static_cast<uint8_t>((blk[row_w[7]] >> shift) & 15u));
                } else {
                    for (uint32_t k = 0; k < span; k++)
                        emit(static_cast<uint8_t>((blk[row_w[sub + k]] >> shift) & 15u));
                }
                xx += span;
            }
        }
        return true;
    }
    bool inside = true;
    for (uint32_t j = 0; j < h; j++) {
        const uint32_t yy = y + j;
        const uint64_t page_row = static_cast<uint64_t>(yy >> 7) * ppr;
        const uint8_t *block_row = kTables.block_tall[(yy >> 4) & 7];
        const uint32_t y_in = yy & 15;
        const uint32_t column = y_in >> 2;
        const uint32_t lower = (y_in >> 1) & 1;
        const uint32_t trade = (lower ^ (column & 1)) << 2;
        const uint32_t col_base = column * 16;
        const uint8_t *col_words = kTables.column_word[yy & 1];
        for (uint32_t i = 0; i < w; i++) {
            const uint32_t xx = x + i;
            const uint32_t shift = ((((xx >> 3) & 3) << 1) | lower) * 4u;
            const uint64_t at = base + ((page_row + (xx >> 7)) * 32 + block_row[(xx >> 5) & 3]) * 64 + col_base +
                                col_words[(xx & 7) ^ trade];
            uint8_t value = 0;
            if (at < word_count)
                value = static_cast<uint8_t>((words[at] >> shift) & 15u);
            else
                inside = false;
            emit(value);
        }
    }
    return inside;
}

} // namespace

TexelPlace place_ct32(uint32_t buffer_width, uint32_t x, uint32_t y) {
    uint32_t page = (y >> 5) * buffer_width + (x >> 6);
    uint32_t block = kTables.block_wide[(y >> 3) & 3][(x >> 3) & 7];
    uint32_t word = ((y >> 1) & 3) * 16 + kTables.column_word[y & 1][x & 7];
    return {(page * 32 + block) * 64 + word, 0};
}

TexelPlace place_t8(uint32_t buffer_width, uint32_t x, uint32_t y) {
    uint32_t page = (y >> 6) * pages_per_row_indexed(buffer_width) + (x >> 7);
    uint32_t block = kTables.block_wide[(y >> 4) & 3][(x >> 4) & 7];
    TexelPlace in = place_in_indexed_block(x & 15, y & 15, false);
    return {(page * 32 + block) * 64 + in.word, in.shift};
}

TexelPlace place_t4(uint32_t buffer_width, uint32_t x, uint32_t y) {
    uint32_t page = (y >> 7) * pages_per_row_indexed(buffer_width) + (x >> 7);
    uint32_t block = kTables.block_tall[(y >> 4) & 7][(x >> 5) & 3];
    TexelPlace in = place_in_indexed_block(x & 31, y & 15, true);
    return {(page * 32 + block) * 64 + in.word, in.shift};
}

TextureMemory::TextureMemory(size_t word_count) : words_(word_count, 0) {}

void TextureMemory::clear() {
    std::fill(words_.begin(), words_.end(), 0u);
}

void TextureMemory::clear_blocks(const uint32_t *blocks, size_t count) {
    const size_t total_blocks = words_.size() / kWordsPerBlock;
    uint32_t *dst = words_.data();
    for (size_t i = 0; i < count; i++) {
        const size_t b = blocks[i];
        if (b < total_blocks)
            std::memset(dst + b * kWordsPerBlock, 0, kWordsPerBlock * sizeof(uint32_t));
    }
}

bool TextureMemory::write_rect_ct32(uint32_t base_word_offset, uint32_t buffer_width, uint32_t width, uint32_t height,
                                    const uint32_t *pixels) {
    return write_rect_ct32(base_word_offset, buffer_width, width, height, pixels, nullptr, nullptr);
}

bool TextureMemory::write_rect_ct32(uint32_t base_word_offset, uint32_t buffer_width, uint32_t width, uint32_t height,
                                    const uint32_t *pixels, uint8_t *written, std::vector<uint32_t> *dirty_blocks) {
    if (base_word_offset % kWordsPerBlock != 0 || buffer_width == 0)
        return false;
    if (width == 0 || height == 0)
        return true;
    const size_t word_count = words_.size();
    const size_t block_count = word_count / kWordsPerBlock;
    const uint64_t base_block = base_word_offset / kWordsPerBlock;
    const uint64_t max_page = static_cast<uint64_t>((height - 1) >> 5) * buffer_width + ((width - 1) >> 6);
    const bool all_in_bounds = static_cast<uint64_t>(base_word_offset) <= word_count &&
                               (max_page + 1) * 2048ull <= word_count - base_word_offset;
    uint32_t *words = words_.data();
    if (all_in_bounds) {
        for (uint32_t y = 0; y < height; y++) {
            const uint64_t page_row = static_cast<uint64_t>(y >> 5) * buffer_width;
            const uint8_t *block_row = kTables.block_wide[(y >> 3) & 3];
            const uint32_t col_base = ((y >> 1) & 3) * 16;
            const uint8_t *col_words = kTables.column_word[y & 1];
            const uint32_t row_off = (y & 1) << 1;
            const bool mark_row = written && (y & 7) == 0;
            const uint32_t *src = pixels + static_cast<size_t>(y) * width;
            uint32_t x = 0;
            for (; x + 8 <= width; x += 8) {
                const uint64_t blk_idx = base_block + (page_row + (x >> 6)) * 32 + block_row[(x >> 3) & 7];
                if (mark_row)
                    mark_dirty_block(blk_idx, block_count, written, dirty_blocks);
                uint32_t *rp = words + blk_idx * 64 + col_base + row_off;
                rp[0] = src[x + 0];
                rp[1] = src[x + 1];
                rp[4] = src[x + 2];
                rp[5] = src[x + 3];
                rp[8] = src[x + 4];
                rp[9] = src[x + 5];
                rp[12] = src[x + 6];
                rp[13] = src[x + 7];
            }
            if (x < width) {
                const uint64_t blk_idx = base_block + (page_row + (x >> 6)) * 32 + block_row[(x >> 3) & 7];
                if (mark_row)
                    mark_dirty_block(blk_idx, block_count, written, dirty_blocks);
                uint32_t *blk = words + blk_idx * 64 + col_base;
                for (uint32_t k = 0; x + k < width; k++)
                    blk[col_words[k]] = src[x + k];
            }
        }
        return true;
    }
    bool inside = true;
    for (uint32_t y = 0; y < height; y++) {
        const uint64_t page_row = static_cast<uint64_t>(y >> 5) * buffer_width;
        const uint8_t *block_row = kTables.block_wide[(y >> 3) & 3];
        const uint32_t col_base = ((y >> 1) & 3) * 16;
        const uint8_t *col_words = kTables.column_word[y & 1];
        const uint32_t *src = pixels + static_cast<size_t>(y) * width;
        for (uint32_t x = 0; x < width; x++) {
            const uint64_t blk_idx = base_block + (page_row + (x >> 6)) * 32 + block_row[(x >> 3) & 7];
            const uint64_t at = blk_idx * 64 + col_base + col_words[x & 7];
            if (at < word_count) {
                words[at] = src[x];
                mark_dirty_block(blk_idx, block_count, written, dirty_blocks);
            } else {
                inside = false;
            }
        }
    }
    return inside;
}

bool TextureMemory::write_rect_t8(uint32_t tbp_block, uint32_t tbw, uint32_t width, uint32_t height,
                                  const uint8_t *pixels, uint8_t *written, std::vector<uint32_t> *dirty_blocks) {
    if (width == 0 || height == 0)
        return true;
    const size_t word_count = words_.size();
    const size_t block_count = word_count / kWordsPerBlock;
    const uint64_t base_block = tbp_block;
    const uint64_t base = base_block * kWordsPerBlock;
    const uint32_t ppr = pages_per_row_indexed(tbw);
    const uint64_t max_page = static_cast<uint64_t>((height - 1) >> 6) * ppr + ((width - 1) >> 7);
    const bool all_in_bounds = base <= word_count && (max_page + 1) * 2048ull <= word_count - base;
    uint32_t *words = words_.data();
    if (all_in_bounds) {
        for (uint32_t y = 0; y < height; y++) {
            const uint64_t page_row = static_cast<uint64_t>(y >> 6) * ppr;
            const uint8_t *block_row = kTables.block_wide[(y >> 4) & 3];
            const uint32_t y_in = y & 15;
            const uint32_t column = y_in >> 2;
            const uint32_t lower = (y_in >> 1) & 1;
            const uint32_t trade = (lower ^ (column & 1)) << 2;
            const uint32_t col_base = column * 16;
            const uint8_t *col_words = kTables.column_word[y & 1];
            uint8_t row_w[8];
            for (uint32_t k = 0; k < 8; k++)
                row_w[k] = col_words[k ^ trade];
            const bool mark_row = written && (y & 15) == 0;
            const uint8_t *src = pixels + static_cast<size_t>(y) * width;
            uint32_t x = 0;
            for (; x + 8 <= width; x += 8) {
                const uint64_t blk_idx = base_block + (page_row + (x >> 7)) * 32 + block_row[(x >> 4) & 7];
                if (mark_row)
                    mark_dirty_block(blk_idx, block_count, written, dirty_blocks);
                const uint32_t shift = ((((x >> 3) & 1) << 1) | lower) * 8u;
                const uint32_t inv_mask = ~(0xFFu << shift);
                uint32_t *blk = words + blk_idx * 64 + col_base;
                for (uint32_t k = 0; k < 8; k++) {
                    uint32_t &wref = blk[row_w[k]];
                    wref = (wref & inv_mask) | (static_cast<uint32_t>(src[x + k]) << shift);
                }
            }
            if (x < width) {
                const uint64_t blk_idx = base_block + (page_row + (x >> 7)) * 32 + block_row[(x >> 4) & 7];
                if (mark_row)
                    mark_dirty_block(blk_idx, block_count, written, dirty_blocks);
                const uint32_t shift = ((((x >> 3) & 1) << 1) | lower) * 8u;
                const uint32_t inv_mask = ~(0xFFu << shift);
                uint32_t *blk = words + blk_idx * 64 + col_base;
                for (uint32_t k = 0; x + k < width; k++) {
                    uint32_t &wref = blk[row_w[k]];
                    wref = (wref & inv_mask) | (static_cast<uint32_t>(src[x + k]) << shift);
                }
            }
        }
        return true;
    }
    for (uint32_t y = 0; y < height; y++) {
        const uint64_t page_row = static_cast<uint64_t>(y >> 6) * ppr;
        const uint8_t *block_row = kTables.block_wide[(y >> 4) & 3];
        const uint32_t y_in = y & 15;
        const uint32_t column = y_in >> 2;
        const uint32_t lower = (y_in >> 1) & 1;
        const uint32_t trade = (lower ^ (column & 1)) << 2;
        const uint32_t col_base = column * 16;
        const uint8_t *col_words = kTables.column_word[y & 1];
        const uint8_t *src = pixels + static_cast<size_t>(y) * width;
        for (uint32_t x = 0; x < width; x++) {
            const uint64_t blk_idx = base_block + (page_row + (x >> 7)) * 32 + block_row[(x >> 4) & 7];
            const uint64_t at = blk_idx * 64 + col_base + col_words[(x & 7) ^ trade];
            if (at >= word_count)
                return false;
            const uint32_t shift = ((((x >> 3) & 1) << 1) | lower) * 8u;
            words[at] = (words[at] & ~(0xFFu << shift)) | (static_cast<uint32_t>(src[x]) << shift);
            mark_dirty_block(blk_idx, block_count, written, dirty_blocks);
        }
    }
    return true;
}

bool TextureMemory::write_rect_t4(uint32_t tbp_block, uint32_t tbw, uint32_t width, uint32_t height,
                                  const uint8_t *pixels, uint8_t *written, std::vector<uint32_t> *dirty_blocks) {
    if (width == 0 || height == 0)
        return true;
    const size_t word_count = words_.size();
    const size_t block_count = word_count / kWordsPerBlock;
    const uint64_t base_block = tbp_block;
    const uint64_t base = base_block * kWordsPerBlock;
    const uint32_t ppr = pages_per_row_indexed(tbw);
    const uint64_t max_page = static_cast<uint64_t>((height - 1) >> 7) * ppr + ((width - 1) >> 7);
    const bool all_in_bounds = base <= word_count && (max_page + 1) * 2048ull <= word_count - base;
    uint32_t *words = words_.data();
    if (all_in_bounds) {
        for (uint32_t y = 0; y < height; y++) {
            const uint64_t page_row = static_cast<uint64_t>(y >> 7) * ppr;
            const uint8_t *block_row = kTables.block_tall[(y >> 4) & 7];
            const uint32_t y_in = y & 15;
            const uint32_t column = y_in >> 2;
            const uint32_t lower = (y_in >> 1) & 1;
            const uint32_t trade = (lower ^ (column & 1)) << 2;
            const uint32_t col_base = column * 16;
            const uint8_t *col_words = kTables.column_word[y & 1];
            uint8_t row_w[8];
            for (uint32_t k = 0; k < 8; k++)
                row_w[k] = col_words[k ^ trade];
            const bool mark_row = written && (y & 15) == 0;
            const size_t row_n = static_cast<size_t>(y) * width;
            uint32_t x = 0;
            for (; x + 8 <= width; x += 8) {
                const uint64_t blk_idx = base_block + (page_row + (x >> 7)) * 32 + block_row[(x >> 5) & 3];
                if (mark_row)
                    mark_dirty_block(blk_idx, block_count, written, dirty_blocks);
                const uint32_t shift = ((((x >> 3) & 3) << 1) | lower) * 4u;
                const uint32_t inv_mask = ~(15u << shift);
                uint32_t *blk = words + blk_idx * 64 + col_base;
                const size_t n = row_n + x;
                if ((n & 1) == 0) {
                    const uint8_t *p = pixels + (n >> 1);
                    for (uint32_t k = 0; k < 4; k++) {
                        const uint32_t b = p[k];
                        uint32_t &w0 = blk[row_w[k * 2]];
                        uint32_t &w1 = blk[row_w[k * 2 + 1]];
                        w0 = (w0 & inv_mask) | ((b & 15u) << shift);
                        w1 = (w1 & inv_mask) | ((b >> 4) << shift);
                    }
                } else {
                    for (uint32_t k = 0; k < 8; k++) {
                        const size_t nk = n + k;
                        const uint32_t idx = (pixels[nk >> 1] >> ((nk & 1) * 4)) & 15u;
                        uint32_t &wref = blk[row_w[k]];
                        wref = (wref & inv_mask) | (idx << shift);
                    }
                }
            }
            if (x < width) {
                const uint64_t blk_idx = base_block + (page_row + (x >> 7)) * 32 + block_row[(x >> 5) & 3];
                if (mark_row)
                    mark_dirty_block(blk_idx, block_count, written, dirty_blocks);
                const uint32_t shift = ((((x >> 3) & 3) << 1) | lower) * 4u;
                const uint32_t inv_mask = ~(15u << shift);
                uint32_t *blk = words + blk_idx * 64 + col_base;
                for (uint32_t k = 0; x + k < width; k++) {
                    const size_t nk = row_n + x + k;
                    const uint32_t idx = (pixels[nk >> 1] >> ((nk & 1) * 4)) & 15u;
                    uint32_t &wref = blk[row_w[k]];
                    wref = (wref & inv_mask) | (idx << shift);
                }
            }
        }
        return true;
    }
    for (uint32_t y = 0; y < height; y++) {
        const uint64_t page_row = static_cast<uint64_t>(y >> 7) * ppr;
        const uint8_t *block_row = kTables.block_tall[(y >> 4) & 7];
        const uint32_t y_in = y & 15;
        const uint32_t column = y_in >> 2;
        const uint32_t lower = (y_in >> 1) & 1;
        const uint32_t trade = (lower ^ (column & 1)) << 2;
        const uint32_t col_base = column * 16;
        const uint8_t *col_words = kTables.column_word[y & 1];
        const size_t row_n = static_cast<size_t>(y) * width;
        for (uint32_t x = 0; x < width; x++) {
            const uint64_t blk_idx = base_block + (page_row + (x >> 7)) * 32 + block_row[(x >> 5) & 3];
            const uint64_t at = blk_idx * 64 + col_base + col_words[(x & 7) ^ trade];
            if (at >= word_count)
                return false;
            const size_t n = row_n + x;
            const uint32_t idx = (pixels[n >> 1] >> ((n & 1) * 4)) & 15u;
            const uint32_t shift = ((((x >> 3) & 3) << 1) | lower) * 4u;
            words[at] = (words[at] & ~(15u << shift)) | (idx << shift);
            mark_dirty_block(blk_idx, block_count, written, dirty_blocks);
        }
    }
    return true;
}

bool TextureMemory::read_ct32(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                              uint32_t *out) const {
    return read_ct32_impl(words_.data(), words_.size(), tbp_block, tbw, x, y, w, h,
                          [&](uint32_t value) { *out++ = value; });
}

bool TextureMemory::read_t8(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                            uint8_t *out) const {
    return read_t8_impl(words_.data(), words_.size(), tbp_block, tbw, x, y, w, h,
                        [&](uint8_t value) { *out++ = value; });
}

bool TextureMemory::read_t4(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                            uint8_t *out) const {
    return read_t4_impl(words_.data(), words_.size(), tbp_block, tbw, x, y, w, h,
                        [&](uint8_t value) { *out++ = value; });
}

bool TextureMemory::read_ct32_rgba(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                   uint8_t *rgba) const {
    return read_ct32_impl(words_.data(), words_.size(), tbp_block, tbw, x, y, w, h, [&](uint32_t value) {
        put_rgba_word(rgba, value);
        rgba += 4;
    });
}

bool TextureMemory::read_t8_rgba(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                 const uint32_t palette[256], uint8_t *rgba) const {
    return read_t8_impl(words_.data(), words_.size(), tbp_block, tbw, x, y, w, h, [&](uint8_t index) {
        put_rgba_word(rgba, palette[index]);
        rgba += 4;
    });
}

bool TextureMemory::read_t4_rgba(uint32_t tbp_block, uint32_t tbw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                 const uint32_t palette[256], uint8_t *rgba) const {
    return read_t4_impl(words_.data(), words_.size(), tbp_block, tbw, x, y, w, h, [&](uint8_t index) {
        put_rgba_word(rgba, palette[index]);
        rgba += 4;
    });
}

bool TextureMemory::read_palette(uint32_t cbp_block, bool four_bit, uint32_t out[256]) const {
    std::fill(out, out + 256, 0u);
    if (four_bit) {
        uint32_t colors[16];
        bool inside = read_ct32(cbp_block, 1, 0, 0, 8, 2, colors);
        std::copy(colors, colors + 16, out);
        return inside;
    }
    uint32_t colors[256];
    bool inside = read_ct32(cbp_block, 1, 0, 0, 16, 16, colors);
    for (uint32_t i = 0; i < 256; i++)
        out[i] = colors[csm1_position(i)];
    return inside;
}

void decode_ct32(const uint32_t *pixels, size_t count, uint8_t *rgba) {
    for (size_t i = 0; i < count; i++) {
        uint32_t c = pixels[i];
        rgba[i * 4 + 0] = static_cast<uint8_t>(c);
        rgba[i * 4 + 1] = static_cast<uint8_t>(c >> 8);
        rgba[i * 4 + 2] = static_cast<uint8_t>(c >> 16);
        rgba[i * 4 + 3] = static_cast<uint8_t>(c >> 24);
    }
}

void decode_indexed(const uint8_t *indices, size_t count, const uint32_t palette[256], uint8_t *rgba) {
    for (size_t i = 0; i < count; i++)
        decode_ct32(&palette[indices[i]], 1, rgba + i * 4);
}

void alpha_to_full_scale(uint8_t *rgba, size_t count) {
    for (size_t i = 0; i < count; i++) {
        uint32_t a = rgba[i * 4 + 3] * 255u / 128u;
        rgba[i * 4 + 3] = static_cast<uint8_t>(std::min(a, 255u));
    }
}

} // namespace zgc
