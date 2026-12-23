/* Shared YUV-to-RGBA conversion and optional classic FMV post-processing (chroma smoothing and
 * block-boundary deblocking) used by zv.cpp and zv_pss.cpp. Internal to the video module. */
#ifndef ZOHAR_ZV_CONVERT_H
#define ZOHAR_ZV_CONVERT_H

#include "zohar/zv.h"

#include <cstdint>
#include <vector>

#ifdef ZOHAR_HAVE_FFMPEG
extern "C" {
#include <libavutil/frame.h>
}
#endif

namespace zv {

struct ConvertPool;

/* Reusable per-movie scratch buffers (single-threaded SD strip + lazy worker pool with
 * per-thread L2-resident strip buffers for HD/4K frames) so frame conversion allocates nothing
 * during playback. */
struct ConvertScratch {
    std::vector<int16_t> y;
    std::vector<int16_t> y_deb;
    std::vector<int16_t> u;
    std::vector<int16_t> v;
    std::vector<uint8_t> yc;
    ConvertPool *pool = nullptr;

    ConvertScratch() = default;
    ~ConvertScratch();
    ConvertScratch(const ConvertScratch &) = delete;
    ConvertScratch &operator=(const ConvertScratch &) = delete;
    ConvertScratch(ConvertScratch &&other) noexcept;
    ConvertScratch &operator=(ConvertScratch &&other) noexcept;
};

/* Converts planar 8-bit YUV (4:2:0, 4:2:2 or 4:4:4) into RGBA with alpha 128, applying options
 * (or the active global options when options is null). hd selects BT.709 over BT.601;
 * chroma_left selects MPEG-2 left-cosited horizontal chroma siting over MPEG-1 centered siting. */
void convert_planes_u8(int width, int height, const uint8_t *y_data, int y_stride, const uint8_t *u_data, int u_stride,
                       const uint8_t *v_data, int v_stride, int shift_x, int shift_y, bool full_range, bool hd,
                       bool chroma_left, const ZvFilterOptions *options, ConvertScratch &scratch,
                       std::vector<uint8_t> &out);

/* Same for 10-bit (or higher, shifted right by shift) planar YUV in uint16_t samples. */
void convert_planes_u16(int width, int height, const uint16_t *y_data, int y_stride_bytes, const uint16_t *u_data,
                        int u_stride_bytes, const uint16_t *v_data, int v_stride_bytes, int shift_x, int shift_y,
                        int shift, bool full_range, bool hd, bool chroma_left, const ZvFilterOptions *options,
                        ConvertScratch &scratch, std::vector<uint8_t> &out);

#ifdef ZOHAR_HAVE_FFMPEG
/* Converts a decoded AVFrame into RGBA using the active global ZvFilterOptions. Returns Z_OK or
 * Z_ERROR_UNSUPPORTED. */
int convert_avframe(const AVFrame *f, bool probed_replacement, bool mpeg2_default_left, ConvertScratch &scratch,
                    std::vector<uint8_t> &out);
#endif

} // namespace zv

#endif
