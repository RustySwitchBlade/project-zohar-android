/* Decoded pictures on the render services.
 *
 * The original moved a decoded picture to the hardware with an image transfer, either into
 * a picture buffer (the pixels became part of the frame) or into texture memory (a later
 * sprite showed them). The port keeps such a picture in a runtime image of the render
 * services and draws it into the frame being built.
 *
 * It also answers the opposite transfer, the read of a rectangle of picture memory that the
 * JPEG encoder used for snapshots and save thumbnails. */
#ifndef X3_PICTURE_H
#define X3_PICTURE_H

#include "engine/zgs_texture_set.h"
#include "zohar/zr.h"

/* The image tied to a decode destination. owner_key names the destination: any address that
 * stays the same for as long as the picture is in use, for example the buffer the original
 * decoded into or an object of the screen that shows it. The first call creates the image,
 * later calls return it, and a call with another size replaces it. Null when there is no
 * session or no room. Fill it with zr_image_update: RGBA, 4 bytes per pixel, alpha on the
 * original scale. */
ZrImage *x3_picture_image(const void *owner_key, int width, int height);
/* Monotonic generation of the current image for owner_key, incremented each time an image is
 * created. Returns 0 when owner_key has no live image. */
uint64_t x3_picture_image_generation(const void *owner_key);
/* Destroys the image of a destination. */
void x3_picture_release(const void *owner_key);

/* The state of a plain image transfer into the picture buffer: the texels replace color and
 * alpha, nearest sampling, no blending, no tests, no depth write. The mask follows the top
 * alpha bit of the texels, as it did when the transfer stored them. */
void x3_picture_transfer_state(ZrState *state);

/* Draws the image as one sprite into the frame being built. x, y, width and height are in
 * pixels of the original drawing space. depth uses 24 bits, larger is nearer. state gives
 * the states the original draw used and its texture reference is replaced by the image. A
 * null state stands for x3_picture_transfer_state. */
void x3_picture_draw(ZrImage *image, int x, int y, int width, int height, uint32_t depth, const ZrState *state);

/* Blacks what a wider picture has beside the original's 512 columns. A draw that replaced the whole frame
 * in the original (a decoded picture transferred into the picture buffer) replaces the whole of a wider one
 * as well: the picture stays in the middle with black sides, and nothing the frame held before shows beside
 * it. Does nothing on the original width. Call it just before such a draw, in its layer. */
void x3_picture_black_sides(void);
/* Opaque black over the rectangle from (x0, y0) to (x1, y1), in pixels of the original drawing
 * space, written without tests. */
void x3_picture_black(int x0, int y0, int x1, int y1);

/* An area of picture memory outside the picture buffers, which the original filled with a
 * draw and then read back (the reduced copy of the screen for a save thumbnail). base is
 * the base value the original gave to the read, in its units. The pixels are RGBA and stay
 * the caller's: they must remain valid until the area is removed with a null pointer. */
void x3_picture_area_set(int base, const void *rgba, int width, int height);

/* Reads a rectangle of picture memory as RGBA, 4 bytes per pixel, rows of width pixels.
 * base selects a registered area. Any other base is one of the picture buffers and reads
 * the game target of the last finished frame. Positions outside the source repeat its
 * nearest edge pixel. Returns 0, or -1 when nothing could be read. */
int x3_picture_read(int base, int x, int y, int width, int height, void *rgba_out);

/* ---- Texture sets read to a buffer of the game ----
 *
 * The original read a texture set file into a buffer and sent its rectangles to texture
 * memory before drawing (xglPacketTextureTrans). The port keeps the twin of the set with the
 * buffer the game read the file to (engine/zgs_texture_set.h), so that the drawing code that
 * knows the buffer finds the pictures. A buffer holds one set at a time. */

/* Opens the twin of the set at game_path for buffer. Returns the number of images, or -1
 * when the render pack has no twin of it (logged). */
int x3_picture_set_load(const void *buffer, const char *game_path);
/* The image of the set of buffer that the original sampled with these values (see
 * zgs_texture_set_image), with 32-bit pixels. Null when the buffer has no set or the set has
 * no such image. */
ZrImage *x3_picture_set_image(const void *buffer, unsigned int base_block, unsigned int buffer_width, int *width,
                              int *height);
/* Closes the set of buffer. */
void x3_picture_set_release(const void *buffer);
/* Closes the sets of every buffer from start to start + size, memory whose use ends. */
void x3_picture_set_release_range(const void *start, size_t size);

/* ---- The texture sets uploaded ----
 *
 * A draw of the original named its texture by a place in texture memory: what it found there was
 * what the last upload had put there. The port keeps the order of the uploads (xglPacketTextureTrans
 * of a buffer that holds a set) and looks a place up in the sets, the last one uploaded first. */

/* Notes the set of buffer as the last one uploaded at the base of the texture area. */
void x3_picture_set_uploaded(const void *buffer);
/* Notes the set of buffer as the last one uploaded at base_offset blocks from the base of the
 * texture area (for example aux_page2, 1024 blocks past texture_base). */
void x3_picture_set_uploaded_at(const void *buffer, unsigned int base_offset);
/* The image at a place of texture memory, by the values the original sampled it with (see
 * zgs_texture_set_image; base_block and palette_block count from the base of the texture area).
 * Null when no uploaded set has such an image. */
/* Pixels the original loaded into texture memory with a plain image transfer (no texture set): width x height pixels
 * at base_block (blocks of the whole memory, as the transfer named them), RGBA 4 bytes per pixel with alpha on the
 * original scale. The load is newer than every set uploaded before it, so x3_picture_uploaded_image finds it at that
 * place until a set is uploaded after it. */
void x3_picture_load(unsigned int base_block, const void *rgba, int width, int height);
ZrImage *x3_picture_uploaded_image(unsigned int base_block, unsigned int buffer_width, unsigned int pixel_format,
                                   int match_palette, unsigned int palette_block, int *width, int *height);

#endif
