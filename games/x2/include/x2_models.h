/* The twins of the models and texture files the game holds in memory.
 *
 * The game loads a model file and its texture file whole and hands the model library their
 * addresses. The scene renderer draws from their twins, which the render pack holds under
 * the content key of the bytes (games/x2/convert/x2_model_twin.h, x2_txy.h). These functions
 * find the twin of the bytes at an address, open it on first use and keep it for the address. */
#ifndef X2_MODELS_H
#define X2_MODELS_H

#include "zohar/zr_scene.h"

#include <stddef.h>
#include <stdint.h>

/* The twin of the model whose file image starts at model. Null when the bytes are no model,
 * the render pack has no twin of them (logged once per model) or there is no session. */
ZrModel *x2_model_twin(const void *model);
/* The twin of one set of the texture file whose image starts at textures: the set of a
 * model's layer. Null as above. */
ZrTextureSet *x2_texture_set_twin(const void *textures, unsigned int set);
/* Closes the twins of every address from start to start + size: memory whose use ends. */
void x2_models_release_range(const void *start, size_t size);
/* Closes every twin. */
void x2_models_release_all(void);
/* Increments whenever models are released or cleared, so callers caching by model pointer can invalidate. */
uint32_t x2_models_generation(void);

#endif
