/* The images of effect files on the render services.
 *
 * The original sent the image and palette chunks of an effect file to the hardware's
 * texture memory before it drew the file's particles, and a particle named its picture by
 * the two places there: the base of the image and the base of the palette. The converter
 * performs those uploads offline and stores every pair of an image and a palette that the
 * game draws as one decoded picture in the file's twin (a texture set twin of the render
 * pack, see x1_texture_twin.h of the converter). This glue finds the twin of an effect file
 * that is in memory and hands out the resident image of a pair.
 *
 * The twin is found by the bytes of the file, because the image mapper receives a file in
 * memory and not its path: FNV-1a of 64 bits over the bytes from the start of the file to
 * the end of the last chunk header of the chunk walk names the entry
 * "twin:effect:<16 hexadecimal digits>" of the render pack. */
#ifndef X1_EFFECT_IMAGE_H
#define X1_EFFECT_IMAGE_H

#include <stdint.h>

#include "zohar/zr.h"

typedef struct X1EffectImages X1EffectImages;

/* The lookup key of an effect file in memory. */
uint64_t x1_effect_file_key(const void *file);

/* Opens the images of an effect file in memory. Null when there is no session with render
 * services, when the render pack has no twin for the file (a file without images has none)
 * or when the twin cannot be read. The _keyed variant takes a precomputed x1_effect_file_key. */
X1EffectImages *x1_effect_images_open(const void *file);
X1EffectImages *x1_effect_images_open_keyed(const void *file, uint64_t file_key);
/* Releases the images. No later draw may name one of them. Frames already handed over keep
 * theirs. A null set is accepted. */
void x1_effect_images_close(X1EffectImages *images);

/* The resident image of an image chunk read through a palette chunk. The two blocks are the
 * places the image mapper computes for the chunks: their running address in the list's
 * texture area, in blocks, counted from the start of the area. The image is created on its
 * first use. Null when the twin has no picture of the pair. width and height receive the
 * size in pixels and may be null. */
ZrImage *x1_effect_images_find(X1EffectImages *images, unsigned int image_block, unsigned int palette_block,
                               int *width, int *height);
/* The number of pictures of the set, and the blocks and the size of picture index. Returns
 * 0, or -1 for an index out of range. */
int x1_effect_images_count(const X1EffectImages *images);
int x1_effect_images_info(const X1EffectImages *images, int index, unsigned int *image_block,
                          unsigned int *palette_block, int *width, int *height);

/* Sets open at this moment. */
int x1_effect_images_open_count(void);

#endif
