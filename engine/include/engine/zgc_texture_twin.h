/* The texture set twin: the pictures of a texture set, decoded for the renderer. Shared by
 * the games' converters.
 *
 * A texture set is a list of uploads into the console's texture memory. What a picture looks
 * like is decided by the code that draws from the memory: the base of the window it samples,
 * the buffer width, the pixel format, the rectangle inside the texture and, for the indexed
 * formats, the palette. A twin is therefore built from a list of windows. The builder
 * performs the uploads into the model of the texture memory (zgc_gsmem.h) and reads each
 * window back in its format. Which windows a set gets is a rule of each game's converter.
 *
 * Twin layout, version 1, and version 2, which adds the smaller levels of an image (a texture
 * that the drawing code samples with mipmapping). A twin without levels is written in version 1.
 * All values little-endian.
 *
 *   +0   u32     magic "ZTX1"
 *   +4   u32     version
 *   +8   u8[16]  content key: XXH3-128, canonical form, of the whole texture set file, or of
 *                the bytes of an embedded set from its header to the end of its last image
 *                (embedded_set_span)
 *   +24  u32     size of the twin in bytes
 *   +28  u32     image count
 *   +32  image records, 48 bytes each:
 *          +0   u16  width in pixels
 *          +2   u16  height in pixels
 *          +4   u32  format of the stored pixels: always 3, RGBA with 4 bytes per pixel
 *          +8   u32  version 1: palette entries stored with the image, always 0. Version 2: the
 *                    number of smaller levels stored after the image's pixels, 0 for none
 *          +12  u32  flags: where the window comes from (kTextureImage values). Twins
 *                    written before the rules 2 and 3 existed have zero here
 *          +16  u64  offset of the pixels from the start of the twin
 *          +24  u64  offset of a palette: zero
 *        the window of the original texture memory that the image was read from, which is
 *        what identifies the image to the code that draws it:
 *          +32  u32  base of the window in blocks of 64 words, counted from the address the
 *                    set's first word is loaded to (the drawing code's base less the load
 *                    base of the set)
 *          +36  u16  buffer width in units of 64 pixels
 *          +38  u16  pixel format of the window, by the console's code: 0 for 32-bit pixels,
 *                    0x13 for 8-bit indices, 0x14 for 4-bit indices
 *          +40  u16  x of the window's left edge inside the texture
 *          +42  u16  y of its top edge
 *          +44  u32  base of the palette in blocks, counted like the window base, or
 *                    0xFFFFFFFF for a window without a palette
 *   pixels: per image width * height * 4 bytes, row by row from the top, in the order red,
 *           green, blue, alpha. Alpha is on the original scale, where 128 is opaque. Indexed
 *           windows are stored resolved through their palette. An image with smaller levels has
 *           their pixels right after its own, level 1 first: level n is max(1, width >> n) by
 *           max(1, height >> n) pixels, read from the window of that level (texture_twin_level_size).
 *
 *
 * The run time finds an image by its window values (engine/zgs_texture_set.h) and never
 * looks at the original file's pixels. */
#ifndef ZOHAR_ZGC_TEXTURE_TWIN_H
#define ZOHAR_ZGC_TEXTURE_TWIN_H

#include "engine/zgc_gsmem.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zgc {

const uint32_t kTextureTwinMagic = 0x3158545Au; /* "ZTX1" */
const uint32_t kTextureTwinVersion = 1;
const uint32_t kTextureTwinVersionLevels = 2; /* with the smaller levels of the images */
/* The most smaller levels an image can have: the console's mipmapping reads up to six. */
const uint32_t kTextureTwinMaxLevels = 6;
const size_t kTextureTwinHeaderSize = 32;
const size_t kTextureTwinRecordSize = 48;
const uint32_t kTextureTwinFormatRgba = 3;
const uint32_t kTextureTwinNoPalette = 0xFFFFFFFFu;

/* The console's codes of the pixel formats a window can have. */
const uint32_t kPixelFormatCt32 = 0x00, kPixelFormatT8 = 0x13, kPixelFormatT4 = 0x14;

/* Where the window of an image comes from: the flags of an image record. */
const uint32_t kTextureImageFromTable = 1, /* the table of x1_texture_twin.cpp */
    kTextureImageFromModel = 2,            /* a material of a model drawn with the set */
    kTextureImageWholeUpload = 4,          /* a whole upload read as 32-bit pixels */
    kTextureImageIndexedGuess = 8;         /* an upload read as an indexed sheet through a palette upload */
/* The flags from 16 up belong to the game's converter. */

/* One picture of a set, as the drawing code selects it. */
struct TextureWindow {
    uint32_t base_block;    /* from the set's load address, in blocks */
    uint32_t buffer_width;  /* in units of 64 pixels */
    uint32_t pixel_format;  /* kPixelFormat */
    uint32_t palette_block; /* kTextureTwinNoPalette for 32-bit windows */
    uint32_t x, y, width, height;
};
/* The order of the images of a twin built from model materials. */
bool texture_window_less(const TextureWindow &a, const TextureWindow &b);
bool texture_window_equal(const TextureWindow &a, const TextureWindow &b);
/* Sorts a list into that order and drops the repeats. */
void sort_texture_windows(std::vector<TextureWindow> &windows);
/* The place of a window in a sorted list, or -1. */
int64_t find_texture_window(const std::vector<TextureWindow> &sorted, const TextureWindow &window);

/* A twin read back. The pointers reach into the twin's bytes. */
struct TextureTwinImage {
    uint32_t width = 0, height = 0;
    uint32_t flags = 0; /* kTextureImage */
    TextureWindow window = {};
    const uint8_t *rgba = nullptr;
    /* The number of smaller levels, whose pixels follow those of rgba (version 2). */
    uint32_t levels = 0;
};
/* The size of level n of an image of width by height pixels: each side halved n times, at least 1. */
void texture_twin_level_size(uint32_t width, uint32_t height, uint32_t level, uint32_t &level_width,
                             uint32_t &level_height);
/* The bytes of an image's pixels with its smaller levels. */
uint64_t texture_twin_image_bytes(uint32_t width, uint32_t height, uint32_t levels);
struct TextureTwinView {
    uint32_t version = 0;
    uint8_t content_key[16] = {};
    std::vector<TextureTwinImage> images;
};

/* A texture set with its uploads performed: the state of the texture memory after the set
 * was sent, and which blocks of the memory the set wrote. A game's converter derives from it
 * to load the forms of a set that only that game has. */
class TextureSetSource {
  public:
    explicit TextureSetSource(size_t word_count = TextureMemory::kTextureAreaWords);
    struct Upload {
        uint32_t block;        /* destination, in blocks from the set's load address */
        uint32_t buffer_width; /* in units of 64 pixels */
        uint32_t width, height;
        uint32_t pixel_format; /* the format the upload was sent in */
    };
    /* A texture set file ("XTX", zgc_xtx.h). */
    bool load_xtx(const uint8_t *data, size_t size, std::string &error);
    const uint8_t *content_key() const { return key_; }
    const std::vector<Upload> &uploads() const { return uploads_; }
    /* True when every block that the window and its palette read was written by the set. */
    bool covers(const TextureWindow &window) const;
    /* Reads a window into width * height * 4 bytes R, G, B, A with alpha on the original
     * scale. False when the window has values out of range or reaches outside the memory. */
    bool decode(const TextureWindow &window, uint8_t *rgba) const;
    /* The windows of a set that no drawing code is known for: the whole rectangle of every
     * 32-bit upload, in upload order. When the set has palette uploads (16 x 16 for 256
     * colors, 8 x 2 for 16 colors), every other upload follows once per palette as the
     * indexed sheet it would be. Each window comes with its flags. */
    void default_windows(std::vector<TextureWindow> &windows, std::vector<uint32_t> &flags) const;

  protected:
    /* Empties the memory and the lists before a load. When word_count is non-zero and differs
     * from the current memory size, resizes the memory. */
    void reset(size_t word_count = 0);
    /* Notes that the set wrote the block of a word of the memory. */
    void mark(uint32_t word);
    TextureMemory memory_;
    std::vector<uint8_t> written_; /* one per block */
    std::vector<uint32_t> dirty_blocks_;
    std::vector<Upload> uploads_;
    uint8_t key_[16] = {};
};

/* Builds a twin from a loaded set and its windows. flags may be null (all zero). Fails when
 * a window has values out of range or reaches outside the texture memory. */
bool build_texture_twin(const TextureSetSource &source, const TextureWindow *windows, const uint32_t *flags,
                        size_t window_count, std::vector<uint8_t> &twin, std::string &error);

/* build_texture_twin with smaller levels: levels, when not null, holds per window the windows of
 * its levels 1, 2 and so on (empty for none), each of the size texture_twin_level_size gives, read
 * through the palette of the level's own window. A twin with any level is written in version 2. */
bool build_texture_twin_levels(const TextureSetSource &source, const TextureWindow *windows, const uint32_t *flags,
                               const std::vector<TextureWindow> *levels, size_t window_count,
                               std::vector<uint8_t> &twin, std::string &error);

/* Builds the twin of a texture set file from its windows. The content key is computed from
 * the bytes given. Fails when the file is not a texture set or a window reaches outside the
 * texture memory. */
bool build_texture_twin(const uint8_t *data, size_t size, const TextureWindow *windows, size_t window_count,
                        std::vector<uint8_t> &twin, std::string &error);

/* Checks a twin and gives access to its images. */
bool parse_texture_twin(const uint8_t *twin, size_t size, TextureTwinView &view, std::string &error);

/* An image of a twin as export_texture_twin_images wrote it. */
struct ExportedTextureImage {
    std::string name; /* its picture's file name, NN.png (zr_twin_image_name) */
    uint32_t index = 0;
    uint32_t width = 0, height = 0;
    uint32_t levels = 0; /* its smaller levels, which are not written */
    uint32_t flags = 0;  /* kTextureImage */
    TextureWindow window = {};
};
/* Writes every image of a twin of this layout (the twins of texture sets, of the sets models are
 * drawn with, of effect files and of picture sets) into folder, the folder of the game path the twin
 * belongs to (textures/<path>/ of an extracted tree or a mod), as NN.png by its index, the picture that
 * the key <path>.edit\NN.png of a mod replaces, exactly as the run's dump writes it (zr_image_write_png, alpha from 0
 * to 255), with folder/index.txt holding a line per image: its name, size and window. folder is made when it is
 * missing, and its index is written anew. The images are added to images. False, with error, when the twin cannot be
 * read or a file cannot be written. */
bool export_texture_twin_images(const uint8_t *twin, size_t size, const std::string &folder,
                                std::vector<ExportedTextureImage> &images, std::string &error);

} // namespace zgc

#endif
