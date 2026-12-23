/* Draws the player's menus (ZrGpuStyledList, zr_gpu.h) with the graphics library. Internal to
 * base/render/gpu/: zr_gpu.cpp calls it while it records a present. */
#ifndef ZOHAR_ZR_GPU_STYLED_H
#define ZOHAR_ZR_GPU_STYLED_H

#include "zohar/zr_gpu.h"

#include <webgpu/webgpu.h>

#include <utility>
#include <vector>

struct ZrGpuStyled;

ZrGpuStyled *zr_gpu_styled_create(WGPUDevice device, WGPUQueue queue);
void zr_gpu_styled_destroy(ZrGpuStyled *s);
/* Records the list's drawing over target (width x height pixels of format, already holding the
 * picture). The list's parameters are written to the queue at once, so the commands must be
 * submitted after this call and before the next. */
void zr_gpu_styled_record(ZrGpuStyled *s, WGPUCommandEncoder encoder, WGPUTextureView target, WGPUTextureFormat format,
                          int width, int height, const ZrGpuStyledList *list);
/* Records the drawing of the list's textures alone (zr_gpu_styled_make_textures) and gives the ranges of commands
 * that drew them. The same holds for the queue. */
void zr_gpu_styled_textures(ZrGpuStyled *s, WGPUCommandEncoder encoder, const ZrGpuStyledList *list,
                            std::vector<std::pair<uint32_t, uint32_t>> &parts);
/* A present without a list: frees the textures of the window's size until the next list. */
void zr_gpu_styled_rest(ZrGpuStyled *s);
/* The same, and the buffers of the triangles. */
void zr_gpu_styled_trim(ZrGpuStyled *s);
/* Drops any cached bind group referencing a texture view about to be destroyed. */
void zr_gpu_styled_forget_texture(ZrGpuStyled *s, WGPUTextureView view);

/* From zr_gpu.cpp: the graphics library's objects of a texture. */
WGPUTexture zr_gpu_texture_object(ZrGpuTexture *t);
WGPUTextureView zr_gpu_texture_view(ZrGpuTexture *t);
/* The texture holds one channel (ZR_GPU_FORMAT_R8), drawn as white with that coverage. */
bool zr_gpu_texture_single(const ZrGpuTexture *t);

#endif
