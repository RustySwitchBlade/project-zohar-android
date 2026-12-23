/* The model twin of a pxy model (Episode II and III, engine/zgc_pxy.h), written in the layout the
 * scene renderer reads (engine/zgc_model_twin.h, version 7). games/x2/convert/x2_model_twin.h
 * names these functions for Episode II.
 *
 * How the file's parts become the twin's:
 *   - A mesh is a block, in the file's order, so block i of the twin is mesh entry i of the
 *     file and a part of the file names its block by its mesh index.
 *   - A triangle strip is a run. A vertex batch whose vertices start new strips gives one run
 *     per strip. A run names the material that the last material batch before it stated.
 *   - A material batch is a material: its two texture windows from the texture and clamp
 *     registers (bases counted from the texture area), its flags, colours, kind, blend
 *     registers and texture window. Equal materials of a model are stored once. The frames
 *     of a texture animation follow their material as materials of their own, each with one
 *     frame's window.
 *   - Positions keep the texture coordinate u in their fourth lane, v is the second
 *     coordinate, with the strip bit as the file has it. Colours are the byte colours, a batch
 *     with one colour repeats it. Face vectors are the face normals of the blocks that have
 *     them.
 *   - A skinned block has joint indices and weights. Index 0 is the part's own matrix and
 *     index n + 1 is the n-th joint matrix the model library gives for the part: the file's
 *     reference byte divided by 4. A vertex of a batch without joints has index 0 with a
 *     weight of 1.
 *   - Matrices: the default part matrices twice (one per geometry record), then the joint
 *     base matrices and the default joint matrices.
 *   - Episode III: the positions and normals of fixed-point batches are stored converted
 *     (zgc_pxy.h).
 *   - The vertex-format word of each material is ModelTwinMaterial::vertex_format, in both games
 *     (Episode II's map models use its bit 0x1 too).
 *
 * The content key is how the run time finds the twin of a model it holds in memory. The game
 * writes into a loaded model (the values of its tracks), so the key covers only what it leaves
 * alone: XXH3-128 over two keys of 16 bytes each, the one of the header from +0x10 to +0x80
 * (name, counts and offsets) and the one of the mesh data, from the offset at +0x4c to the
 * mesh entries at +0x3c. A second model inside a file is a model of its own with its own key. */
#ifndef ZOHAR_ZGC_PXY_TWIN_H
#define ZOHAR_ZGC_PXY_TWIN_H

#include "engine/zgc_model_twin.h"
#include "engine/zgc_pxy.h"

namespace zgc {

/* The first block of the texture area, which the texture bases of a model count from. */
const uint32_t kPxyTextureAreaBlock = kTextureAreaBlock;

void pxy_content_key(const uint8_t *data, size_t length, uint8_t key[16]);

/* Builds the twin of a parsed model. data must be the bytes the model was parsed from. */
bool build_model_twin(const PxyFile &file, const uint8_t *data, ModelTwin &twin, std::string &error);

/* The revision of what this builder writes, named in the manifests of the render packs so that a
 * change makes them stale: 2 keeps the vertex-format word of every material (both games), 3 omits
 * or zeroes no-normal batch normals and repairs non-finite face normals and wide vertex normals. */
const uint32_t kPxyTwinRevision = 3;

/* The levels a model asks of a texture: the window of a mipmapped material's texture (TEX0 and
 * the region of CLAMP) and the windows of its levels 1 to MXL, at the bases and buffer widths of
 * MIPTBP1 and MIPTBP2, in the base's pixel format and through the base's palette (the console
 * takes CBP from TEX0 for every level), each side halved per level. */
struct TextureLevelRequest {
    TextureWindow base = {};
    std::vector<TextureWindow> levels;
};

/* Collects the raw (un-deduplicated) level requests of a model's mipmapped materials, for
 * parallel extraction followed by ordered merging with merge_level_requests. */
void extract_model_level_requests(const PxyFile &model, std::vector<TextureLevelRequest> &raw);
/* Merges raw level requests into requests in order, returning the number of conflicts. */
uint64_t merge_level_requests(const std::vector<TextureLevelRequest> &raw, std::vector<TextureLevelRequest> &requests);
/* Adds the levels the mipmapped materials of a model ask of its textures to requests, once per
 * base window. Returns the number of materials that ask other levels of a window than a material
 * before them, which keep the first's. */
uint64_t model_level_requests(const PxyFile &model, std::vector<TextureLevelRequest> &requests);

} // namespace zgc

#endif