/* A rewrite of WGSL source for shader compilers that fail on functions that are handed textures. */
#ifndef ZR_WGSL_HANDLES_H
#define ZR_WGSL_HANDLES_H

#include <string>

/* The source with every function that takes a texture or a sampler as a parameter replaced by one copy
 * per set of globals it is called with, the copy reading those globals itself (area_mean(tex, lo, hi)
 * becomes area_mean__tex(lo, hi)). The shader compiler of Mali's Vulkan driver on Android ends the
 * program on a function that reads a texture it was handed. Comments are dropped, lines keep their
 * numbers up to the first replaced function. What could not be rewritten is named in problem (a call
 * whose texture argument is not a plain name), and is left as it was. A source without such functions
 * comes back unchanged. */
std::string zr_wgsl_without_handle_params(const char *source, std::string *problem);

#endif
