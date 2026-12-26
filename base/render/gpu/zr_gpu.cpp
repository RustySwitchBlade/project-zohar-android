/* The GPU device layer on wgpu-native. The only file that includes the graphics library's header. */
#include "zohar/zr_gpu.h"
#include "zr_gpu_styled.h"
#include "zr_vk_cache.h"
#include "zr_wgsl_handles.h"
#include "zp_perf_hint.h"

#include "zohar/zdbg_content.h"
#include "zohar/zdbg_problems.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zr_phone.h"

#include <webgpu/webgpu.h>
#include <webgpu/wgpu.h>

#ifdef _WIN32
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_loadso.h>
#endif
#ifdef __linux__
#include <dirent.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cfenv>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

extern const char zr_gpu_shader_draw[];
extern const char zr_gpu_shader_lighting[];
extern const char zr_gpu_shader_present[];
extern const char zr_gpu_shader_area[];
extern const char zr_gpu_shader_shadow[];
extern const char zr_gpu_shader_shadow_receiver[];
extern const char zr_gpu_shader_shadow_tiles[];
extern const char zr_gpu_shader_views[];

namespace {

const WGPUTextureFormat kColorFormat = WGPUTextureFormat_RGBA8Unorm;
const WGPUTextureFormat kDepthFormat = WGPUTextureFormat_Depth24PlusStencil8;
/* The sets of extra outputs, one bit per kind. */
const int kOutputSets = 1 << ZR_GPU_OUTPUT_KINDS;
const uint32_t kUniformStride = 256; /* a multiple of every backend's uniform offset alignment */
/* Blocks of the image passes' parameters, each at a multiple of kUniformStride. */
const uint32_t kImageUniformSlots = 512;
const int kSamplerCount = 160;
/* The sampler bits the device adds for a draw that samples a texture's smaller levels
 * (ZrGpuDrawParams.levels): a linear blend between levels, and a filter within a level above
 * level 0 that is not the one of ZR_SAMPLER_LINEAR. From bit 5, the anisotropy: 0 none, 1 to 4
 * for 2, 4, 8 and 16 samples. The samplers are made at their first use. */
const int kSamplerLevels = 1 << 3, kSamplerMinOther = 1 << 4, kSamplerAnisotropyShift = 5;
/* The card's level below which a draw with ZR_GPU_LEVELS_CARD samples level 0 as without levels: the
 * texture drawn at more than half its size (ZrGpuTextureLevels). */
const float kCardLevelStart = 1.0f;

struct DrawUniform {
    float target_space[4]; /* target width, target height, space_x, space_y */
    float bias[4];         /* layer 1 point sampling bias (xy), layer 2 point sampling bias (zw) */
    /* The level of detail of a texture with smaller levels (ZrGpuTextureLevels): k, scale, the
     * highest level (negative for the nearest level, 0 for level 0 alone) and q_scale; for
     * ZR_GPU_LEVELS_CARD the bias, the level where the card's levels start, 0 and -1. */
    float levels[4];
    uint32_t light[4]; /* the draw's lighting record in lane 0 (ZrGpuDrawParams.lighting - 1), the blend's part
                        * in lane 1, the second layer's lighting record + 1 in lane 2, reflect | (contact << 16) in lane 3 */
    /* Packed modes & flags (draw.wgsl):
     *   packed0[0]: layer 1 tfx(0..1), tcc(2), alpha_test(3..5), textured(6..7), alpha_ref(8..15),
     *               fog_enable(16), alpha_test_invert(17), alpha_aa(18..19), rmh_bits(20..22), sample_filter(23..24)
     *   packed0[1]: layer 1 flags_w (premultiply 0..1, integer_color 2, hdr 3, pbr 4, norm 5, rmh 6, norm_rg 7, luma 8..31)
     *   packed0[2]: layer 1 fog_r(0..7), fog_g(8..15), fog_b(16..23), fix(24..31)
     *   packed0[3]: layer 2 tfx(0..1), tcc(2), alpha_test(3..5), textured(6..7), alpha_ref(8..15),
     *               fog_enable(16), premultiply(17..18), integer_color(19), blend(20..21), write_alpha(22)
     *   packed1[0]: layer 2 fog_r(0..7), fog_g(8..15), fog_b(16..23), fix(24..31) */
    uint32_t packed0[4];
    uint32_t packed1[4];
};
static_assert(sizeof(DrawUniform) <= 128, "DrawUniform must fit within 128-byte immediate data");
static_assert(sizeof(DrawUniform) % 16 == 0, "DrawUniform must match WGSL 16-byte struct stride");

/* The presentation pass's parameters (struct Blit of present.wgsl). */
struct BlitUniform {
    float source_size[4];
    float dest[4];
    float blend[4];
    float hdr[4];
};

enum class CmdType {
    PassBegin,
    Draw,
    PassEnd,
    Copy,
    Compute,
    Readback,
    Resolve,
    ShadowPass,
    ShadowDraw,
    ShadowTiles,
    ShadowReceiverPass,
    ShadowReceiverDraw,
    Image,
    ImageCompute
};

struct Cmd {
    CmdType type;
    ZrGpuTexture *color = nullptr, *depth = nullptr; /* pass begin, or copy from and to */
    ZrGpuClear clear = {};
    ZrGpuPipeline *pipeline = nullptr;
    ZrGpuTexture *texture = nullptr;
    int sampler = 0;
    uint32_t first = 0, count = 0, uniform = 0;
    int32_t base_vertex = 0; /* added to every index of an indexed draw from buffers of compute work */
    bool indexed = false;    /* first and count address the index stream */
    bool scissor = false;
    int sx = 0, sy = 0, sw = 0, sh = 0;
    float blend_constant = 0;
    /* A draw from buffers of compute work instead of the streams (null: the streams), and the
     * buffer of their ZrGpuSurface (null: the surface stream). */
    WGPUBuffer vertex_buffer = nullptr, index_buffer = nullptr, surface_buffer = nullptr;
    /* The second-layer vertices of a draw with a second layer: the buffer and the byte offset of
     * the second vertex of vertex 0. */
    WGPUBuffer second_buffer = nullptr;
    uint64_t second_offset = 0;
    /* The second layer's texture (null for none) and sampler. */
    ZrGpuTexture *texture2 = nullptr;
    int sampler2 = 0;
    /* Pass begin: the extra outputs, by kind. */
    ZrGpuTexture *outputs[ZR_GPU_OUTPUT_KINDS] = {};
    /* Compute: the pipeline, its buffers, the workgroups and the timing bits. */
    WGPUComputePipeline compute = nullptr;
    WGPUBindGroup group = nullptr;
    uint32_t groups[3] = {};
    int timing = 0;
    /* A read back: the buffer, the range and the slot the bytes go to. */
    WGPUBuffer from = nullptr;
    uint64_t from_offset = 0, size = 0;
    int slot = -1;
    /* A pass of the debug views over the whole of color, with its group in group. */
    WGPURenderPipeline resolve = nullptr;
    /* A shadow pass: the map and its layer (in slot). A shadow draw: its record in uniform. A pass
     * of the map's tiles: the map, its layer (in slot) and the pass (in first: 0 the tiles, 1 around
     * them). */
    ZrGpuShadowMap *shadow_map = nullptr;
    /* An image pass whose program reads the shadow map: the lighting group goes at group 1. */
    bool lit_group = false;
    /* Pass begin: depth and stencil attachment is read-only (zr_gpu_pass_begin_depth_read_only). */
    bool depth_read_only = false;
};

/* A buffer that the device time of a span of dispatches is read back through, a frame or two
 * later. */
struct SpanSlot {
    WGPUBuffer buffer = nullptr;
    std::atomic<int> state{0}; /* 0 free, 1 mapping, 2 mapped, 3 failed */
};
const int kSpanSlots = 4;

/* A buffer that the times of a frame's passes come back through, with the kind of each pair of
 * queries (kUntimed for a pair left out) and the number of queries. */
struct TimingSlot {
    WGPUBuffer buffer = nullptr;
    std::atomic<int> state{0}; /* 0 free, 1 mapping, 2 mapped, 3 failed */
    std::vector<uint8_t> kinds;
    uint32_t queries = 0;
};
const int kTimingSlots = 4;
/* Queries of one frame's passes: a pair per pass. The queries of each encode start at a multiple
 * of kTimingAlign, so that their resolve lands at an offset the library accepts (256 bytes). */
const uint32_t kTimingQueries = 1024;
const uint32_t kTimingAlign = 32;
const uint8_t kUntimed = 255;

/* The textures of a group of a draw with a second layer, with their samplers. */
struct TexturePair {
    ZrGpuTexture *first, *second;
    uint8_t sampler, second_sampler;
    bool operator==(const TexturePair &o) const {
        return first == o.first && second == o.second && sampler == o.sampler && second_sampler == o.second_sampler;
    }
};
struct TexturePairHash {
    size_t operator()(const TexturePair &p) const {
        return std::hash<const void *>()(p.first) * 31u + std::hash<const void *>()(p.second) * 7u + p.sampler * 3u +
               p.second_sampler;
    }
};

/* A buffer that a read of zr_gpu_readback_record comes back through. */
struct ReadbackSlot {
    WGPUBuffer buffer = nullptr;
    uint64_t capacity = 0, size = 0;
    uint64_t ticket = 0;       /* 0 while free */
    std::atomic<int> state{0}; /* 0 free, 1 mapping, 2 mapped, 3 failed, 4 recorded, 5 encoded */
};
const int kReadbackSlots = 8;

WGPUStringView sv(const char *text) {
    WGPUStringView view;
    view.data = text;
    view.length = WGPU_STRLEN;
    return view;
}

int log_channel() {
    static const int channel = zlog_channel("gpu");
    return channel;
}

/* A buffer that the draws of one encode take their data from. Data is written to the queue
 * as it is added, at the end of what the stream already holds, and the stream starts again
 * at its beginning after each encode. */
struct Stream {
    WGPUBuffer buffer = nullptr;
    uint64_t capacity = 0; /* bytes */
    uint64_t used = 0;     /* bytes written since the last encode */
    uint64_t given = 0;    /* of them, the bytes given: a write at a place beyond the end leaves a gap */
    /* What the buffer holds from its start, as last written. A frame that draws what the frame
     * before drew writes only the parts that differ (stream_write). */
    std::vector<uint8_t> shadow;
    uint64_t peak_used = 0;
    uint32_t shrink_frames = 0;
};

/* The counters of the last present or flush, for the inspector on another thread. */
struct LastStats {
    std::mutex mutex;
    ZrGpuStats stats = {};
};
LastStats last_stats;

/* A draw of the pixels whose blend factor C is above 1.0: its blend state, and the word of the
 * draw program's blend_part that says what the fragment stage writes (draw.wgsl). */
struct AboveDraw {
    WGPUBlendOperation op = WGPUBlendOperation_Add;
    WGPUBlendFactor src = WGPUBlendFactor_One, dst = WGPUBlendFactor_Zero;
    uint32_t form = 0;
};

/* How a blend state draws the pixels whose factor is above 1.0: in no draw of its own (the factor
 * takes no part, or cannot be above 1.0), in one draw, or in two, the first of which leaves a
 * value in the target's color that the second finishes. exact is false for the forms that no
 * pair of draws gives. */
struct AbovePlan {
    int count = 0;
    AboveDraw draws[2];
    bool exact = true;
};

/* A draw program (zr_gpu_program_count): what the graphics library compiles for a pipeline of the
 * draws, the module and entry point of each stage (names written in create_pipeline, which live as
 * long as the program) and the constants of the fragment stage. */
struct DrawProgram {
    WGPUShaderModule vertex_module = nullptr, fragment_module = nullptr;
    const char *vertex_entry = "", *fragment_entry = "";
    uint8_t second = 0, level_rule = 0, discards = 0, dither = 0;
    bool operator==(const DrawProgram &o) const {
        return vertex_module == o.vertex_module && fragment_module == o.fragment_module && second == o.second &&
               level_rule == o.level_rule && discards == o.discards && dither == o.dither &&
               std::strcmp(vertex_entry, o.vertex_entry) == 0 && std::strcmp(fragment_entry, o.fragment_entry) == 0;
    }
};

} // namespace

struct ZrGpuTexture {
    WGPUTexture texture = nullptr;
    WGPUTextureView view = nullptr;
    WGPUTextureView depth_view = nullptr; /* the depth alone, of a sampled depth and mask texture */
    WGPUTextureView srgb_view = nullptr;  /* lazy RGBA8UnormSrgb view for hardware linear-light area resolve */
    int width = 0, height = 0, format = 0, usage = 0;
    int levels = 1;                        /* zr_gpu_texture_create_levels */
    int space_width = 0, space_height = 0; /* zr_gpu_texture_set_space */
    int scale = 1;                         /* zr_gpu_texture_set_scale */
    WGPUBindGroup bind_groups[kSamplerCount] = {};
    WGPUBindGroup srgb_present_group = nullptr;
    uint32_t pairs = 0; /* groups of draws with a second layer that name it (ZrGpuDevice.pair_groups) */
    ZrGpuTexture *pbr_normal = nullptr; /* optional companion tangent-space normal map (non-owning) */
    ZrGpuTexture *pbr_rmh = nullptr;    /* optional companion roughness/metallic/height map (non-owning) */
    /* The highest alpha byte the texture can hold: of the writes so far for an image, 255 for a
     * target, whose draws are not followed. */
    int alpha_high = 0;
    /* True when alpha is stored normalized so 1.0 equals the console's opaque 128 (e.g. BC DDS). */
    bool alpha_norm = false;
    /* Optional 3-bit ZrPbrRmhFlag channel-presence mask for RMH companion maps (0 = use rmh.a). */
    uint8_t rmh_flags = 0;
};

struct ZrGpuShadowMap {
    WGPUTexture texture = nullptr;
    WGPUTextureView array_view = nullptr;   /* every layer, for the lit draws */
    std::vector<WGPUTextureView> layer_views; /* one per layer, for its depth pass */
    /* The owner of each texel's caster (16-bit unsigned), with the same views. */
    WGPUTexture owners = nullptr;
    WGPUTextureView owner_array_view = nullptr;
    std::vector<WGPUTextureView> owner_layer_views;
    /* The nearest/farthest depth, caster ground bounds (RGBA32Float) and caster owner (R32Uint)
     * of each tile and its 3x3 neighbourhood (shadow_tiles.wgsl compute passes). */
    WGPUTexture tiles[2] = {}, spread[2] = {};
    WGPUTextureView tiles_array_views[2] = {}, spread_array_views[2] = {};
    WGPUBindGroup tile_group = nullptr, spread_group = nullptr;
    /* A word per tile of each layer, set where a caster's pixel lies (shadow.wgsl), cleared before the
     * layer's pass: the tiles' pass reads the texels of the tiles that are set only. The layers lie
     * touched_stride bytes apart, each with the group its depth pass writes it through. */
    WGPUBuffer touched = nullptr;
    uint64_t touched_stride = 0;
    std::vector<WGPUBindGroup> touched_groups;
    /* First opaque static-map receiver surface behind the dynamic casters (shadow_receiver.wgsl),
     * preventing dynamic shadows from passing through solid map geometry onto surfaces behind it.
     * caster_max_depth stores the farthest dynamic caster depth per texel (CompareFunction_Greater)
     * so static surfaces between a caster's upper and lower body do not mask the limbs in front. */
    WGPUTexture caster_max_depth = nullptr;
    WGPUTextureView caster_max_array_view = nullptr;
    std::vector<WGPUTextureView> caster_max_layer_views;
    WGPUTexture receiver_depth = nullptr;
    WGPUTextureView receiver_array_view = nullptr;
    std::vector<WGPUTextureView> receiver_layer_views;
    WGPUBindGroup receiver_tiles_group = nullptr;
    int size = 0, layers = 0, tile_size = 8, tile_side = 0;
    bool wide_owners = false; /* false: R8Uint (owners <= 255), true: R16Uint */
};

struct ZrGpuPipeline {
    WGPURenderPipeline pipeline = nullptr;
    ZrGpuPipelineDesc desc = {};
    uint32_t stencil_reference = 0;
    bool uses_reference = false; /* the mask test or write reads the stencil reference */
    bool uses_constant = false;
    bool reads_surface = false; /* the vertex stage reads a ZrGpuSurface per vertex */
    bool lit = false;           /* the fragment stage lights each pixel and reads the lighting records */
    bool occlude = false;       /* the fragment stage samples post-occlusion ambient occlusion */
    bool soft_particle = false; /* the fragment stage samples read-only depth for soft particles */
    bool second = false; /* the vertex stage reads a second-layer vertex per vertex (ZrGpuPipelineDesc.second) */
    bool depth_only = false; /* vertex-only depth prepass pipeline (ZrGpuPipelineDesc.depth_only) */
    bool discards = true; /* the fragment stage may discard pixels (DISCARDS of draw.wgsl) */
    bool needs_zero_clamp = false; /* subtract blend on RGBA16F: clamp negative RGB to 0 via Max blend */
    /* The same pipeline without discards, for the draws whose pixels all pass (made on first use). */
    ZrGpuPipeline *kept_all = nullptr;
    /* That with the short program for plain draws (fs_plain of draw.wgsl), made on first use. */
    ZrGpuPipeline *plain = nullptr;
    /* Clamp pass for subtract blends on RGBA16F targets (made on first use). */
    ZrGpuPipeline *zero_clamp = nullptr;
    /* The draws of the pixels whose blend factor is above 1.0 (above_plan), made on first use. */
    AbovePlan above_plan;
    ZrGpuPipeline *above[2] = {};
    ~ZrGpuPipeline() {
        delete above[0];
        delete above[1];
        delete kept_all;
        delete plain;
        delete zero_clamp;
    }
};

struct ZrGpuDevice {
    WGPUInstance instance = nullptr;
    WGPUSurface surface = nullptr;
    WGPUAdapter adapter = nullptr;
    WGPUDevice device = nullptr;
    WGPUQueue queue = nullptr;
    WGPUTextureFormat surface_format = WGPUTextureFormat_Undefined;
    int surface_width = 0, surface_height = 0;
    ZrGpuStyled *styled = nullptr; /* draws the player's menus, made at their first present */
    int vsync = ZR_VSYNC_ON;
    int present_mode = -1; /* ZR_GPU_PRESENT_ in use */
    int hdr_mode = ZR_HDR_OFF;
    bool hdr_display = false;
    float hdr_paper_white = 200.0f;
    std::atomic<bool> hdr_active{false};
    bool surface_configured = false;
    ZrGpuInfo info = {};
    std::atomic<uint64_t> errors{0};
    uint32_t upload_rate_mib_s = 0; /* measured at creation */

    /* The draw parameters are immediate data instead of blocks of a uniform buffer. */
    bool immediates = false;
    /* The debug views: triangles drawn as their edges, the draw programs of each view (made on
     * first use), and the passes that turn a depth buffer or the overdraw counts into a picture. */
    bool polygon_lines = false;
    bool bc7 = false; /* textures compressed in blocks */
    WGPUShaderModule view_shaders[ZR_GPU_VIEW_KINDS] = {};
    WGPUShaderModule resolve_shader = nullptr;
    WGPUBindGroupLayout resolve_layouts[2] = {};
    WGPUPipelineLayout resolve_pipeline_layouts[2] = {};
    WGPURenderPipeline resolve_pipelines[2] = {};
    bool resolve_failed[2] = {};
    WGPUBuffer resolve_uniforms[4] = {};
    int resolve_next = 0;
    /* The parameters of the image passes (zr_gpu_image_pass): one buffer of kImageUniformSlots
     * blocks, used in turn, staged in CPU memory and uploaded in one batch at encode_commands, with
     * a small cache of bind groups keyed by (program, inputs). */
    WGPUBuffer image_uniforms = nullptr;
    uint32_t image_next = 0;
    std::vector<uint8_t> image_uniform_staging;
    uint32_t image_batch_start = 0;
    uint32_t image_batch_count = 0;
    struct ImageGroupEntry {
        WGPUBindGroup group = nullptr;
        const void *program = nullptr;
        uint64_t hash = 0;
        uint64_t used = 0;
        int input_count = 0;
        ZrGpuTexture *inputs[ZR_GPU_IMAGE_INPUTS] = {};
    };
    static constexpr int kImageGroupCacheSize = 256;
    static constexpr int kImageGroupProbe = 16;
    ImageGroupEntry image_groups[kImageGroupCacheSize] = {};
    uint64_t image_group_clock = 0;
    /* The programs of image passes and image compute passes made (zr_gpu_image_program_count). */
    std::atomic<int> image_programs_made{0};
    std::atomic<bool> image_parallel_compile{false};
    WGPUShaderModule draw_shader = nullptr, present_shader = nullptr;
    /* The draw programs of the passes with extra outputs, per set (made on first use), and
     * whether a set can be drawn: 0 not tried, 1 yes, -1 no. */
    WGPUShaderModule output_shaders[kOutputSets] = {};
    int output_support[kOutputSets] = {};
    /* Per-pixel lighting: the draw programs that light each pixel, without extra outputs and per
     * set of them (made on first use), the group of the lighting records and the layout of the
     * pipelines that take it, the records of this encode and their buffer, and whether the device
     * can draw so: 0 not tried, 1 yes, -1 no. */
    WGPUShaderModule lit_shader = nullptr;
    WGPUShaderModule lit_output_shaders[kOutputSets] = {};
    WGPUBindGroupLayout lighting_layout = nullptr;
    WGPUPipelineLayout lit_layout = nullptr;
    std::vector<ZrGpuLighting> lighting;
    WGPUBuffer lighting_buffer = nullptr;
    uint64_t lighting_capacity = 0;
    WGPUBindGroup lighting_group = nullptr;
    int lighting_support = 0;
    /* Post-occlusion ambient occlusion for translucent draws (zr_gpu_set_occlusion): the occluded
     * variants of the draw and lit programs, their bind-group and pipeline layouts, the parameter
     * uniform buffer (k, c, cell, 0), a 2-slot bind-group cache (matching AO history ping-pong)
     * and the bound textures/parameters. */
    WGPUShaderModule draw_occlude_shader = nullptr, lit_occlude_shader = nullptr;
    WGPUBindGroupLayout occlusion_layout = nullptr;
    WGPUPipelineLayout draw_occlude_layout = nullptr, lit_occlude_layout = nullptr;
    WGPUBuffer occlusion_uniform = nullptr;
    struct OcclusionGroupSlot {
        WGPUBindGroup group = nullptr;
        ZrGpuTexture *factor = nullptr;
        ZrGpuTexture *distance = nullptr;
    };
    static constexpr int kOcclusionGroupSlots = 2;
    OcclusionGroupSlot occlusion_groups[kOcclusionGroupSlots] = {};
    int occlusion_group_next = 0;
    WGPUBindGroup occlusion_group_active = nullptr;
    ZrGpuTexture *occlusion_factor = nullptr, *occlusion_distance = nullptr;
    float occlusion_params[4] = {};
    bool occluded_recorded = false;
    /* Soft particles (zr_gpu_set_soft_depth): fragment variant of draw.wgsl that reads the pass's
     * read-only depth texture to soften intersections with opaque geometry. */
    WGPUShaderModule draw_soft_shader = nullptr;
    WGPUBindGroupLayout soft_depth_layout = nullptr;
    WGPUPipelineLayout draw_soft_layout = nullptr;
    WGPUBuffer soft_depth_uniform = nullptr;
    struct SoftDepthGroupSlot {
        WGPUBindGroup group = nullptr;
        ZrGpuTexture *depth = nullptr;
    };
    static constexpr int kSoftDepthGroupSlots = 2;
    SoftDepthGroupSlot soft_depth_groups[kSoftDepthGroupSlots] = {};
    int soft_depth_group_next = 0;
    WGPUBindGroup soft_depth_group_active = nullptr;
    ZrGpuTexture *soft_depth = nullptr;
    float soft_depth_params[4] = {};
    bool soft_depth_recorded = false;
    /* Shadow maps: whether the device can draw them (0 not tried, 1 yes, -1 no), the program and the
     * pipelines of the depth passes (without and with the alpha test), their group of the caster
     * data and its buffers (records, items, joint matrices, cascades) with the data of this encode,
     * and what the lit draws read: the parameters' buffer, the map of this
     * encode (null: the blank one) and the map the lighting group was made with. */
    int shadow_support = 0;
    WGPUShaderModule shadow_shader = nullptr;
    WGPUBindGroupLayout shadow_layout = nullptr;
    WGPUPipelineLayout shadow_pipeline_layout = nullptr;
    WGPUBindGroupLayout shadow_touched_layout = nullptr; /* the tiles a depth pass touches */
    WGPURenderPipeline shadow_pipelines[2][2][2] = {}; /* [wide_owners][tile_size == 16][alpha_test] */
    WGPUPipelineLayout shadow_max_pipeline_layout = nullptr;
    WGPURenderPipeline shadow_max_pipelines[2] = {}; /* [alpha_test], depth-only GREATER pass */
    WGPUShaderModule shadow_receiver_shader = nullptr;
    WGPUBindGroupLayout shadow_receiver_tiles_layout = nullptr;
    WGPUPipelineLayout shadow_receiver_pipeline_layout = nullptr;
    WGPURenderPipeline shadow_receiver_pipelines[2][2] = {}; /* [tile_size == 16][alpha_test] */
    WGPUShaderModule shadow_tiles_shader = nullptr;
    WGPUBindGroupLayout shadow_tiles_layouts[2] = {};
    WGPUPipelineLayout shadow_tiles_pipeline_layouts[2] = {};
    WGPUComputePipeline shadow_tiles_pipelines[2] = {}; /* cs_tiles and cs_spread */
    WGPUBuffer shadow_buffers[4] = {};
    uint64_t shadow_capacity[4] = {};
    std::vector<uint8_t> shadow_data[4];
    /* The shadow draws of an encode as the arguments of indirect draws, five words each, in the order of the
     * commands: draws in a row that differ in nothing else go to the card with one call (multi_draw). */
    bool multi_draw = false;
    WGPUBuffer shadow_args_buffer = nullptr;
    uint64_t shadow_args_capacity = 0;
    std::vector<uint32_t> shadow_args;
    WGPUBindGroup shadow_group = nullptr;

    WGPUBuffer shadow_receive_buffer = nullptr;
    ZrGpuShadowReceive shadow_receive = {};
    uint32_t shadow_receiver_layers = 0; /* cascade layers with a ShadowReceiverPass in this encode */
    ZrGpuShadowMap *shadow_map = nullptr;
    ZrGpuShadowMap *shadow_blank = nullptr;
    ZrGpuShadowMap *lighting_group_map = nullptr;
    WGPUBindGroupLayout uniform_layout = nullptr, texture_layout = nullptr, ui_uniform_layout = nullptr,
                        blit_uniform_layout = nullptr;
    WGPUPipelineLayout draw_layout = nullptr, depth_layout = nullptr, blit_layout = nullptr, ui_layout = nullptr;
    WGPUSampler samplers[kSamplerCount] = {};
    WGPUSampler shadow_compare_sampler = nullptr;
    float texture_level_bias = 0.0f; /* zr_gpu_set_texture_level_bias */
    ZrGpuTexture *white = nullptr;
    ZrGpuTexture *default_normal = nullptr, *default_pbr_rmh = nullptr;
    std::unordered_map<TexturePair, WGPUBindGroup, TexturePairHash> pair_groups;
    /* Draws with a second layer: whether the device draws them as two draws give them (0 not tried,
     * 1 yes, -1 no), and the rule of whole levels of its card (LEVEL_RULE of draw.wgsl). */
    int second_support = 0;
    bool second_exact = false; /* the rule gave the two draws' picture byte for byte */
    int level_rule = 0;
    std::unordered_map<uint64_t, ZrGpuPipeline *> pipelines;
    /* The library's pipelines by the key of their mask class: states that differ only in the
     * mask reference share one. */
    std::unordered_map<uint64_t, WGPURenderPipeline> handles;
    std::mutex computes_mutex;
    std::vector<ZrGpuCompute *> computes;
    /* The draw programs of the pipelines made (zr_gpu_program_count). */
    std::vector<DrawProgram> programs;
    WGPURenderPipeline blit_pipeline = nullptr, ui_pipeline = nullptr;

    Stream vertex_stream, index_stream, surface_stream, second_stream;
    std::vector<uint32_t> index_scratch; /* indices with their base vertex added */
    std::vector<uint32_t> run_starts;    /* overlap_runs */
    WGPUBuffer uniform_buffer = nullptr;
    uint64_t uniform_capacity = 0;
    WGPUBindGroup uniform_group = nullptr;
    WGPUBuffer ui_vertex_buffer = nullptr, ui_index_buffer = nullptr, ui_uniform_buffer = nullptr;
    uint64_t ui_vertex_capacity = 0, ui_index_capacity = 0;
    WGPUBindGroup ui_uniform_group = nullptr;
    WGPUBuffer blit_uniform_buffer = nullptr;
    WGPUBindGroup blit_uniform_group = nullptr;

    std::vector<DrawUniform> uniforms;
    std::unordered_map<uint64_t, uint32_t> uniform_index; /* hash of a block to its index */
    std::vector<uint8_t> uniform_staging;                 /* the blocks at their stride */
    std::vector<Cmd> commands;
    ZrGpuStats stats = {};
    /* The last submission, and that of each frame that may still be running on the device. */
    WGPUSubmissionIndex last_submission = 0;
    bool submitted = false;
    bool pending_writes = false;
    WGPUSubmissionIndex pending_upload_submission = 0;
    bool has_pending_upload = false;
    std::deque<WGPUSubmissionIndex> frames_in_flight;
    std::deque<uint64_t> frames_in_flight_ns; /* when each of them was handed to the device */
    bool behind = false;                      /* the device is far behind the program (catch_up) */
    uint32_t live_textures = 0;
    uint64_t live_texture_bytes = 0;
    bool in_pass = false;
    ZrGpuTexture *pass_color = nullptr;
    ZrGpuTexture *pass_depth = nullptr;
    bool pass_has_depth = false;
    bool pass_depth_read_only = false;
    int pass_outputs = 0; /* the extra outputs of the open pass, one bit per kind */

    /* Compute work: what the device offers, and the queries that time a dispatch. */
    ZrGpuComputeCaps compute = {};
    WGPUQuerySet timestamp_set = nullptr;
    WGPUBuffer timestamp_resolve = nullptr, timestamp_read = nullptr;
    /* The spans of recorded dispatches: their queries, the buffers they come back through, the
     * slot of the span encoded last (mapped after its submission), and the last result. */
    WGPUQuerySet span_set = nullptr;
    WGPUBuffer span_resolve = nullptr;
    SpanSlot span_slots[kSpanSlots];
    int span_next = 0, span_pending = -1;
    uint64_t span_ns = 0;
    /* The device time of the passes (ZrGpuStats.timed_ns): the queries of the frame so far with
     * the kind of each pair, the first query not yet resolved, the buffer they are resolved into,
     * the slots they come back through (the one copied last is mapped after its submission) and
     * the sums of what came back. */
    WGPUQuerySet timing_set = nullptr;
    WGPUBuffer timing_resolve = nullptr;
    uint32_t timing_queries = 0, timing_resolved = 0;
    uint32_t timing_frame_counter = 0;
    bool timing_decided = false, timing_this_frame = false;
    std::vector<uint8_t> timing_kinds;
    TimingSlot timing_slots[kTimingSlots];
    int timing_next = 0, timing_pending = -1;
    uint64_t timed_frames = 0, timed_passes = 0, timed_ns[ZR_GPU_TIMED_KINDS] = {}, timed_longest_ns = 0,
             timed_span_ns = 0;
    /* The reads that nothing waits for, and the slots whose copy the last encode made. */
    ReadbackSlot readback_slots[kReadbackSlots];
    std::vector<int> readback_encoded;
    uint64_t readback_tickets = 0;
};

struct ZrGpuBuffer {
    WGPUBuffer buffer = nullptr;
    uint64_t size = 0;
    std::vector<uint8_t> shadow; /* what zr_gpu_buffer_write_changed wrote, from the start */
};

struct ZrGpuCompute {
    WGPUShaderModule shader = nullptr;
    WGPUComputePipeline pipeline = nullptr;
    WGPUBindGroupLayout layout = nullptr;
    struct GroupEntry {
        WGPUBindGroup group = nullptr;
        uint64_t used = 0;
        std::vector<WGPUBuffer> buffers;
        std::vector<uint64_t> sizes;
    };
    std::vector<GroupEntry> groups;
    uint64_t group_clock = 0;
};

namespace {

/* zr_gpu_upload_timing */
struct UploadTiming {
    std::atomic<uint64_t> writes{0}, bytes{0}, ns{0};
} g_upload_timing;

/* zr_gpu_upload_probe_mib_s */
std::atomic<uint32_t> g_upload_probe_mib_s{0};

/* zr_gpu_set_pass_timing: 0 = off, N > 0 = sample 1 in every N frames. */
std::atomic<uint32_t> g_pass_timing_every{0};
std::atomic<int> g_pass_timing_state{-1};

uint64_t timing_now_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

void count_timed_upload(uint64_t bytes, uint64_t start_ns) {
    const uint64_t ns = timing_now_ns() - start_ns;
    g_upload_timing.writes.fetch_add(1, std::memory_order_relaxed);
    g_upload_timing.bytes.fetch_add(bytes, std::memory_order_relaxed);
    g_upload_timing.ns.fetch_add(ns, std::memory_order_relaxed);
}

/* A queue write of a buffer, timed when it is large enough for the time to be the copy's. */
void write_buffer(WGPUQueue queue, WGPUBuffer buffer, uint64_t offset, const void *data, size_t size) {
    if (size < ZR_GPU_TIMED_UPLOAD_BYTES) {
        wgpuQueueWriteBuffer(queue, buffer, offset, data, size);
        return;
    }
    const uint64_t start = timing_now_ns();
    wgpuQueueWriteBuffer(queue, buffer, offset, data, size);
    count_timed_upload(size, start);
}

void on_log(WGPULogLevel level, WGPUStringView message, void *) {
    int zlevel = level == WGPULogLevel_Error ? ZLOG_ERROR : level == WGPULogLevel_Warn ? ZLOG_WARN : ZLOG_DEBUG;
    zlog_write(log_channel(), zlevel, "%.*s", static_cast<int>(message.length), message.data ? message.data : "");
}

void on_error(WGPUDevice const *, WGPUErrorType type, WGPUStringView message, void *user, void *) {
    ZrGpuDevice *d = static_cast<ZrGpuDevice *>(user);
    d->errors.fetch_add(1);
    zlog_write(log_channel(), ZLOG_ERROR, "graphics error %d: %.*s", static_cast<int>(type),
               static_cast<int>(message.length), message.data ? message.data : "");
    static const ZdbgProblem kGpuError = {"gpu.error", ZDBG_ERROR, "problem.gpu.error", "problem.gpu.error.advice", 0};
    /* The detector of that name can be switched off; it counts each error it reports. */
    if (!zdbg_detector_enabled("gpu.error"))
        return;
    zdbg_detector_fired("gpu.error");
    zdbg_problem(&kGpuError, "graphics error %d: %.*s", static_cast<int>(type), static_cast<int>(message.length),
                 message.data ? message.data : "");
}

void on_lost(WGPUDevice const *, WGPUDeviceLostReason reason, WGPUStringView message, void *, void *) {
    /* Reason 1 is the ordinary destruction at shutdown. */
    if (static_cast<int>(reason) != 1 && message.length > 0)
        zlog_write(log_channel(), ZLOG_WARN, "device lost: %.*s", static_cast<int>(message.length), message.data);
}

void on_adapter(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void *user,
                void *quiet) {
    if (status == WGPURequestAdapterStatus_Success)
        *static_cast<WGPUAdapter *>(user) = adapter;
    else if (!*static_cast<bool *>(quiet))
        zlog_write(log_channel(), ZLOG_ERROR, "no graphics adapter: %.*s", static_cast<int>(message.length),
                   message.data ? message.data : "");
}

void on_device(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void *user, void *) {
    if (status == WGPURequestDeviceStatus_Success)
        *static_cast<WGPUDevice *>(user) = device;
    else
        zlog_write(log_channel(), ZLOG_ERROR, "no graphics device: %.*s", static_cast<int>(message.length),
                   message.data ? message.data : "");
}

WGPUShaderModule make_shader(ZrGpuDevice *d, const char *source, const char *label) {
    /* The shader compiler of Mali's Vulkan driver ends the program on a function that reads a texture it was
     * handed: on Android every such function becomes copies that read the globals themselves (zr_wgsl_handles.h).
     * ZOHAR_GPU_REWRITE=1 does the same on a computer, to check the shaders of a new version. */
#ifdef __ANDROID__
    static const bool rewrite = true;
#else
    static const bool rewrite = [] {
        const char *asked = std::getenv("ZOHAR_GPU_REWRITE");
        return asked && asked[0] == '1';
    }();
#endif
    std::string rewritten;
    if (rewrite) {
        std::string problem;
        rewritten = zr_wgsl_without_handle_params(source, &problem);
        if (!problem.empty())
            zlog_write(log_channel(), ZLOG_WARN, "shader %s: %s", label ? label : "", problem.c_str());
        source = rewritten.c_str();
    }
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = sv(source);
    WGPUShaderModuleDescriptor desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    desc.nextInChain = &wgsl.chain;
    desc.label = sv(label);
    return wgpuDeviceCreateShaderModule(d->device, &desc);
}

WGPUBuffer make_buffer(ZrGpuDevice *d, uint64_t size, WGPUBufferUsage usage) {
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.size = size;
    desc.usage = usage;
    return wgpuDeviceCreateBuffer(d->device, &desc);
}

void grow_buffer(ZrGpuDevice *d, WGPUBuffer *buffer, uint64_t *capacity, uint64_t needed, WGPUBufferUsage usage) {
    if (needed <= *capacity)
        return;
    uint64_t size = std::max<uint64_t>(*capacity, 64 * 1024);
    while (size < needed)
        size *= 2;
    if (*buffer) {
        /* Released, not destroyed: submitted work may still read the old buffer. */
        wgpuBufferRelease(*buffer);
    }
    *buffer = make_buffer(d, size, usage | WGPUBufferUsage_CopyDst);
    *capacity = size;
}

/* A set of sampler bits held to the samplers there are. kSamplerCount is no power of two, so a mask
 * would drop the anisotropy bits (2x, 4x and 8x once drew as none). */
int sampler_index(int sampler) {
    return std::clamp(sampler, 0, kSamplerCount - 1);
}

/* The sampler of a set of sampler bits (ZR_SAMPLER_ and the device's own), made at its first use. */
WGPUSampler sampler_of(ZrGpuDevice *d, int i) {
    i = sampler_index(i);
    if (d->samplers[i])
        return d->samplers[i];
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    WGPUFilterMode filter = (i & ZR_SAMPLER_LINEAR) ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    WGPUFilterMode other = (i & ZR_SAMPLER_LINEAR) ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear;
    sd.magFilter = filter;
    sd.minFilter = (i & kSamplerMinOther) ? other : filter;
    sd.mipmapFilter = (i & kSamplerLevels) ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest;
    /* Without the levels bit a texture with smaller levels is sampled at level 0. */
    sd.lodMaxClamp = (i & kSamplerLevels) ? 32.0f : 0.0f;
    sd.addressModeU = (i & ZR_SAMPLER_CLAMP_U) ? WGPUAddressMode_ClampToEdge : WGPUAddressMode_Repeat;
    sd.addressModeV = (i & ZR_SAMPLER_CLAMP_V) ? WGPUAddressMode_ClampToEdge : WGPUAddressMode_Repeat;
    sd.addressModeW = WGPUAddressMode_ClampToEdge;
    /* The library takes anisotropy only with every filter linear (zr_gpu_sampler_anisotropy). */
    const int anisotropy = (i >> kSamplerAnisotropyShift) & 7;
    sd.maxAnisotropy = static_cast<uint16_t>(anisotropy > 0 && filter == WGPUFilterMode_Linear &&
                                                     sd.minFilter == WGPUFilterMode_Linear && (i & kSamplerLevels)
                                                 ? 1 << std::min(anisotropy, 4)
                                                 : 1);
    d->samplers[i] = wgpuDeviceCreateSampler(d->device, &sd);
    return d->samplers[i];
}

WGPUBindGroup make_texture_group(ZrGpuDevice *d, ZrGpuTexture *t, int sampler, ZrGpuTexture *second,
                                 int second_sampler) {
    ZrGpuTexture *norm = t->pbr_normal ? t->pbr_normal : (d->default_normal ? d->default_normal : t);
    ZrGpuTexture *rmh = t->pbr_rmh ? t->pbr_rmh : (d->default_pbr_rmh ? d->default_pbr_rmh : t);
    WGPUBindGroupEntry entries[6] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                                     WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    entries[0].binding = 0;
    entries[0].textureView = t->view;
    entries[1].binding = 1;
    entries[1].sampler = sampler_of(d, sampler);
    entries[2].binding = 2;
    entries[2].textureView = second->view;
    entries[3].binding = 3;
    entries[3].sampler = sampler_of(d, second_sampler);
    entries[4].binding = 4;
    entries[4].textureView = norm->view;
    entries[5].binding = 5;
    entries[5].textureView = rmh->view;
    WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    desc.layout = d->texture_layout;
    desc.entryCount = 6;
    desc.entries = entries;
    return wgpuDeviceCreateBindGroup(d->device, &desc);
}

WGPUBindGroup texture_group(ZrGpuDevice *d, ZrGpuTexture *t, int sampler) {
    sampler = sampler_index(sampler);
    if (!t->bind_groups[sampler])
        t->bind_groups[sampler] = make_texture_group(d, t, sampler, d->white ? d->white : t, 0);
    return t->bind_groups[sampler];
}

WGPUTextureView srgb_view_of(ZrGpuTexture *t) {
    if (!t || t->format != ZR_GPU_FORMAT_RGBA8 || !(t->usage & ZR_GPU_USAGE_SAMPLED) ||
        (t->usage & ZR_GPU_USAGE_STORAGE))
        return nullptr;
    if (!t->srgb_view) {
        WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
        vd.format = WGPUTextureFormat_RGBA8UnormSrgb;
        vd.dimension = WGPUTextureViewDimension_2D;
        vd.mipLevelCount = 1;
        vd.arrayLayerCount = 1;
        t->srgb_view = wgpuTextureCreateView(t->texture, &vd);
    }
    return t->srgb_view;
}

WGPUBindGroup srgb_present_group(ZrGpuDevice *d, ZrGpuTexture *t) {
    WGPUTextureView sv_view = srgb_view_of(t);
    if (!sv_view)
        return nullptr;
    if (!t->srgb_present_group) {
        const int lin = sampler_index(ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V | ZR_SAMPLER_LINEAR);
        ZrGpuTexture *second = d->white ? d->white : t;
        ZrGpuTexture *norm = d->default_normal ? d->default_normal : t;
        ZrGpuTexture *rmh = d->default_pbr_rmh ? d->default_pbr_rmh : t;
        WGPUBindGroupEntry entries[6] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                                         WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                                         WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
        entries[0].binding = 0;
        entries[0].textureView = sv_view;
        entries[1].binding = 1;
        entries[1].sampler = sampler_of(d, lin);
        entries[2].binding = 2;
        entries[2].textureView = second->view;
        entries[3].binding = 3;
        entries[3].sampler = sampler_of(d, 0);
        entries[4].binding = 4;
        entries[4].textureView = norm->view;
        entries[5].binding = 5;
        entries[5].textureView = rmh->view;
        WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        desc.layout = d->texture_layout;
        desc.entryCount = 6;
        desc.entries = entries;
        t->srgb_present_group = wgpuDeviceCreateBindGroup(d->device, &desc);
    }
    return t->srgb_present_group;
}

/* The group of a draw with a second layer: its texture and that of the layer (white for none), kept
 * by the pair until either texture is destroyed. */
WGPUBindGroup texture_pair_group(ZrGpuDevice *d, ZrGpuTexture *t, int sampler, ZrGpuTexture *second,
                                 int second_sampler) {
    sampler = sampler_index(sampler);
    second_sampler = sampler_index(second_sampler);
    if (!second)
        return texture_group(d, t, sampler);
    const TexturePair key = {t, second, static_cast<uint8_t>(sampler), static_cast<uint8_t>(second_sampler)};
    auto it = d->pair_groups.find(key);
    if (it != d->pair_groups.end())
        return it->second;
    WGPUBindGroup group = make_texture_group(d, t, sampler, second, second_sampler);
    d->pair_groups.emplace(key, group);
    t->pairs++;
    if (second != t)
        second->pairs++;
    return group;
}

/* Maps the original's blend selectors to a blend state.
 * color = (A - B) * C + D gives each of Cs and Cd a coefficient of the form n * C + m. */
struct Coefficient {
    int by_c; /* -1, 0 or 1 */
    int one;  /* 0 or 1 */
};

bool factor_for(const Coefficient &k, int c, WGPUBlendFactor *factor, bool *negative) {
    static const WGPUBlendFactor kFactor[3] = {WGPUBlendFactor_SrcAlpha, WGPUBlendFactor_DstAlpha,
                                               WGPUBlendFactor_Constant};
    static const WGPUBlendFactor kOneMinus[3] = {WGPUBlendFactor_OneMinusSrcAlpha, WGPUBlendFactor_OneMinusDstAlpha,
                                                 WGPUBlendFactor_OneMinusConstant};
    *negative = false;
    if (c == ZR_SEL_ONE) {
        /* A factor of one: n + m is -1, 0, 1 or 2. Two has no blend factor. */
        int total = k.by_c + k.one;
        *factor = total == 0 ? WGPUBlendFactor_Zero : WGPUBlendFactor_One;
        *negative = total < 0;
        return total <= 1;
    }
    if (k.by_c == 0) {
        *factor = k.one ? WGPUBlendFactor_One : WGPUBlendFactor_Zero;
        return true;
    }
    if (k.by_c == 1 && k.one == 0) {
        *factor = kFactor[c];
        return true;
    }
    if (k.by_c == -1 && k.one == 1) {
        *factor = kOneMinus[c];
        return true;
    }
    if (k.by_c == -1 && k.one == 0) {
        *factor = kFactor[c];
        *negative = true;
        return true;
    }
    /* 1 + C has no blend factor. The nearest state is a factor of one. */
    *factor = WGPUBlendFactor_One;
    return false;
}

bool map_blend(const ZrGpuPipelineDesc &desc, WGPUBlendState *out) {
    int a = desc.blend_a % 3, b = desc.blend_b % 3, c = desc.blend_c % 4, dd = desc.blend_d % 3;
    Coefficient src = {(a == ZR_SEL_CS) - (b == ZR_SEL_CS), dd == ZR_SEL_CS};
    Coefficient dst = {(a == ZR_SEL_CD) - (b == ZR_SEL_CD), dd == ZR_SEL_CD};
    bool src_negative = false, dst_negative = false;
    WGPUBlendFactor src_factor, dst_factor;
    bool exact = factor_for(src, c, &src_factor, &src_negative);
    exact = factor_for(dst, c, &dst_factor, &dst_negative) && exact;
    out->color.operation = WGPUBlendOperation_Add;
    if (src_negative && dst_negative) {
        src_factor = WGPUBlendFactor_Zero;
        dst_factor = WGPUBlendFactor_Zero;
    } else if (src_negative) {
        out->color.operation = WGPUBlendOperation_ReverseSubtract;
    } else if (dst_negative) {
        out->color.operation = WGPUBlendOperation_Subtract;
    }
    out->color.srcFactor = src_factor;
    out->color.dstFactor = dst_factor;
    /* The alpha channel takes the source alpha as it is. */
    out->alpha.operation = WGPUBlendOperation_Add;
    out->alpha.srcFactor = WGPUBlendFactor_One;
    out->alpha.dstFactor = WGPUBlendFactor_Zero;
    return exact;
}

/* The word of blend_part (draw.wgsl) for a draw that writes S = clamp(p Cs + q) with p = p1 c + p0
 * and q = q1 c + q0, c the factor, every coefficient in halves; with alpha_less_one its alpha is
 * c - 1 instead of the alpha the target keeps. */
uint32_t form_word(int p1, int p0, int q1, int q0, bool alpha_less_one = false) {
    auto nibble = [](int v) { return static_cast<uint32_t>(v) & 15u; };
    return 8u | (alpha_less_one ? 16u : 0u) | nibble(p1) << 8 | nibble(p0) << 12 | nibble(q1) << 16 | nibble(q0) << 20;
}

/* The console clamps (A - B) * C + D to 0..255 only at the end (COLCLAMP), so with C above 1.0 the
 * target's coefficient can be negative or above one and the source's term above 255 while the
 * result is not. A blend state of the card clamps its factors and the source color to 0..1, and
 * its target factor cannot be negative. With c = 1 + k the forms are, per coefficient of Cs (s)
 * and of Cd (d):
 *   d = 0 or 1: the fragment stage computes clamp(|s| Cs), added to or taken from Cd: one draw.
 *   d = c: Cd + k Cd is a source factor of Cd with the source k, and a factor of one for Cd. With a
 *     term of Cs beside it the first draw leaves R = clamp(c Cd) or R = max(0, Cd - Cs) and the
 *     second adds Cs to R or scales R by c.
 *   d = 1 + c (s = 0): R = clamp(2 Cd), then R (1 + k / 2).
 *   d = -k, s = c (the normal blend): with Z = min(c Cs, 1) and Y = c Cs - Z, R = max(0, k Cd - Y)
 *     and then Z - R, which is clamp(c Cs - k Cd) since Y is 0 where c Cs is at most 1 and R
 *     holds the clamp where it is above.
 *   d = -c: s = c is c max(0, Cs - Cd); s = 1 is Cs - clamp(c Cd), which is 0 wherever c Cd is
 *     clamped.
 * Three forms with a coefficient 1 + c or with both coefficients depending on c and a term of the
 * same color beside it, (Cd - Cs) C + Cs, (Cd - Cs) C + Cd and (Cs - Cd) C + Cs, have no exact
 * pair and take the nearest. */
AbovePlan above_plan(const ZrGpuPipelineDesc &desc) {
    AbovePlan plan;
    const int c = desc.blend_c % 4;
    if (!desc.blend_enable || desc.view != ZR_GPU_VIEW_NONE || !(desc.color_mask & ZR_COLOR_MASK_RGB) ||
        (c != ZR_SEL_AS && c != ZR_SEL_FIX))
        return plan;
    const int a = desc.blend_a % 3, b = desc.blend_b % 3, dd = desc.blend_d % 3;
    const int s1 = (a == ZR_SEL_CS) - (b == ZR_SEL_CS), s0 = dd == ZR_SEL_CS;
    const int d1 = (a == ZR_SEL_CD) - (b == ZR_SEL_CD), d0 = dd == ZR_SEL_CD;
    if (s1 == 0 && d1 == 0)
        return plan; /* A equals B: the factor takes no part */
    const WGPUBlendOperation add = WGPUBlendOperation_Add, subtract = WGPUBlendOperation_Subtract,
                             reverse = WGPUBlendOperation_ReverseSubtract;
    const WGPUBlendFactor one = WGPUBlendFactor_One, zero = WGPUBlendFactor_Zero, target = WGPUBlendFactor_Dst,
                          alpha = WGPUBlendFactor_SrcAlpha;
    auto put = [&plan](WGPUBlendOperation op, WGPUBlendFactor src, WGPUBlendFactor dst, uint32_t form) {
        AboveDraw &draw = plan.draws[plan.count++];
        draw.op = op;
        draw.src = src;
        draw.dst = dst;
        draw.form = form;
    };
    const uint32_t source = form_word(0, 2, 0, 0);       /* Cs */
    const uint32_t less_one = form_word(0, 0, 2, -2);    /* k, a source factor of Cd */
    const uint32_t by_s = form_word(2 * s1, 2 * s0, 0, 0); /* s Cs */
    if (d1 == 0) {
        if (d0 == 0)
            put(add, one, zero, by_s); /* clamp(s Cs), 0 where s is negative */
        else if (s1 > 0)
            put(add, one, one, by_s);
        else
            put(reverse, one, one, form_word(-2 * s1, -2 * s0, 0, 0));
    } else if (d1 == 1 && d0 == 0) {
        if (s1 == 0 && s0 == 0) {
            put(add, target, one, less_one); /* c Cd */
        } else if (s1 == 0) {
            put(add, target, one, less_one); /* R = clamp(c Cd), then R + Cs */
            put(add, one, one, source);
        } else if (s0 == 0) {
            put(reverse, one, one, source); /* R = max(0, Cd - Cs), then c R */
            put(add, target, one, less_one);
        } else {
            plan.exact = false; /* c Cd - k Cs: clamp(c Cd) - k Cs */
            put(add, target, one, less_one);
            put(reverse, one, one, form_word(2, -2, 0, 0));
        }
    } else if (d1 == 1) {
        put(add, target, one, form_word(0, 0, 0, 2)); /* R = clamp(2 Cd), then R (1 + k / 2) */
        if (s1 == 0) {
            put(add, target, one, form_word(0, 0, 1, -1));
        } else {
            plan.exact = false; /* (1 + c) Cd - c Cs: clamp(2 Cd) - c Cs */
            put(reverse, one, one, form_word(2, 0, 0, 0));
        }
    } else if (d0 == 1) {
        if (s1 == 0) {
            put(add, one, zero, form_word(0, 0, 0, 0)); /* -k Cd: 0 */
        } else {
            put(reverse, one, alpha, form_word(2, 0, 0, -2, true)); /* R = max(0, k Cd - Y) */
            put(subtract, one, one, form_word(2, 0, 0, 0));        /* Z - R */
        }
    } else {
        if (s1 == 0 && s0 == 0) {
            put(add, one, zero, form_word(0, 0, 0, 0)); /* -c Cd: 0 */
        } else if (s1 == 0) {
            put(add, target, one, less_one); /* R = clamp(c Cd), then Cs - R */
            put(subtract, one, one, source);
        } else {
            plan.exact = s0 == 0; /* c (Cs - Cd), and for (1 + c) Cs - c Cd the same without Cs */
            put(subtract, one, one, source); /* R = max(0, Cs - Cd), then c R */
            put(add, target, one, less_one);
        }
    }
    return plan;
}

/* The rules of whole levels that draw.wgsl knows (LEVEL_RULE). */
const int LEVEL_RULES = 3;

uint64_t pipeline_key(const ZrGpuPipelineDesc &desc) {
    const bool depth_only = desc.depth_only != 0;
    const bool has_depth = depth_only || desc.has_depth != 0;
    uint64_t key = 0;
    key = key * 2 + (!depth_only && desc.blend_enable ? 1 : 0);
    key = key * 3 + (!depth_only && desc.blend_enable ? desc.blend_a % 3 : 0);
    key = key * 3 + (!depth_only && desc.blend_enable ? desc.blend_b % 3 : 0);
    key = key * 4 + (!depth_only && desc.blend_enable ? desc.blend_c % 4 : 0);
    key = key * 3 + (!depth_only && desc.blend_enable ? desc.blend_d % 3 : 0);
    key = key * 5 + (has_depth ? desc.depth_test % 5 : 0);
    key = key * 2 + (has_depth && desc.depth_write ? 1 : 0);
    key = key * 3 + (has_depth ? desc.mask_test % 3 : 0);
    key = key * 3 + (has_depth ? desc.mask_write % 3 : 0);
    key = key * 4 + (depth_only ? 0 : (desc.color_mask & 3));
    key = key * 3 + desc.topology % 3;
    key = key * 2 + (has_depth ? 1 : 0);
    key = key * ZR_GPU_VIEW_KINDS + (depth_only ? 0 : desc.view % ZR_GPU_VIEW_KINDS);
    key = key * 2 + (desc.polygon_lines ? 1 : 0);
    /* The extra outputs. What a draw writes matters only where it writes. */
    const int outputs = !depth_only && desc.view == ZR_GPU_VIEW_NONE ? (desc.outputs & (kOutputSets - 1)) : 0;
    const int written = desc.output_write & outputs;
    key = key * kOutputSets + static_cast<uint64_t>(outputs);
    key = key * kOutputSets + static_cast<uint64_t>(written);
    key = key * 2 + (written && desc.output_source == ZR_GPU_OUTPUT_VERTEX ? 1 : 0);
    key = key * 2 + (!depth_only && desc.lighting && desc.view == ZR_GPU_VIEW_NONE ? 1 : 0);
    /* A second layer names the device's rule of whole levels it was made for: 1 + the rule. */
    key =
        key * (1 + LEVEL_RULES) + (!depth_only && desc.view == ZR_GPU_VIEW_NONE ? desc.second % (1 + LEVEL_RULES) : 0);
    key = key * 2 + (!depth_only && desc.dither && desc.view == ZR_GPU_VIEW_NONE ? 1 : 0);
    key = key * 2 + (!depth_only && desc.occlude && desc.view == ZR_GPU_VIEW_NONE && !written ? 1 : 0);
    key = key * 2 +
          (!depth_only && desc.soft_particle && desc.view == ZR_GPU_VIEW_NONE && !written && !desc.lighting &&
                   !desc.occlude && !desc.depth_write
               ? 1
               : 0);
    key = key * 2 + (depth_only ? 1 : 0);
    key = key * 2 + (depth_only ? 0 : (desc.color_format ? 1 : 0));
    return key;
}

/* The key of the library pipeline of a state. The mask test and write enter it as what the
 * stencil unit does with them (test or not, keep, replace or invert the bit), since the
 * reference value they also decide is set per draw. */
uint64_t handle_key(const ZrGpuPipelineDesc &desc) {
    ZrGpuPipelineDesc shared = desc;
    int test = desc.mask_test % 3, write = desc.mask_write % 3;
    if (test != ZR_MASK_TEST_OFF) {
        bool writes_opposite = (test == ZR_MASK_TEST_SET && write == ZR_MASK_WRITE_CLEAR) ||
                               (test == ZR_MASK_TEST_CLEAR && write == ZR_MASK_WRITE_SET);
        shared.mask_test = ZR_MASK_TEST_SET;
        shared.mask_write = writes_opposite ? ZR_MASK_WRITE_CLEAR : ZR_MASK_WRITE_KEEP;
    } else {
        shared.mask_write = write != ZR_MASK_WRITE_KEEP ? ZR_MASK_WRITE_SET : ZR_MASK_WRITE_KEEP;
    }
    return pipeline_key(shared);
}

uint64_t pipeline_handle_key(const ZrGpuPipelineDesc &desc, int part, bool discards, bool plain = false) {
    return ((handle_key(desc) * 4 + static_cast<uint64_t>(part)) * 2 + (discards ? 0 : 1)) |
           (plain ? uint64_t(1) << 63 : 0);
}

/* Whether the draws of a state may take the short program for plain draws: they write the picture alone, with nothing
 * read beside their texture. */
bool plain_state(const ZrGpuPipelineDesc &desc) {
    static const bool wanted = zr_phone_way("ZOHAR_PLAIN_DRAWS");
    return wanted && !desc.depth_only && desc.view == ZR_GPU_VIEW_NONE && !desc.polygon_lines && !desc.lighting &&
           !desc.second && !desc.occlude && !desc.soft_particle && !desc.dither &&
           (desc.output_write & desc.outputs) == 0 && desc.topology % 3 == ZR_TOPOLOGY_TRIANGLES;
}

/* The draw program's source, with its parameter block as immediate data where the device takes
 * them so. */
std::string draw_source(ZrGpuDevice *d) {
    std::string source = zr_gpu_shader_draw;
    if (d->immediates) {
        auto replace = [&source](const char *from, const char *to) {
            for (size_t at = source.find(from); at != std::string::npos; at = source.find(from, at + std::strlen(to)))
                source.replace(at, std::strlen(from), to);
        };
        replace("@group(0) @binding(0) var<uniform> draw: Draw;", "var<immediate> draw: Draw;");
        replace("@group(1)", "@group(0)");
    }
    return source;
}

/* The draw program with the per-pixel lighting after it (lighting.wgsl), whose records are the
 * group after the draw program's own. */
std::string lighting_source(ZrGpuDevice *d) {
    std::string lighting = zr_gpu_shader_lighting;
    if (d->immediates) {
        const char *from = "@group(2)";
        for (size_t at = lighting.find(from); at != std::string::npos; at = lighting.find(from, at))
            lighting.replace(at, std::strlen(from), "@group(1)");
    }
    return draw_source(d) + "\n" + lighting;
}

ZrGpuShadowMap *shadow_map_make(ZrGpuDevice *d, int size, int layers, bool wide_owners = false);

/* The group layout of the lighting records and the layout of the pipelines that take them: the
 * draw program's groups and the records' after them. The group holds the shadow map too: its
 * parameters, its textures of every layer, which the draws gather 2 x 2 texels at a time, and the
 * sampler of the gathers (nearest, clamped), a blank map of one texel when the encode has none. */
void make_lighting_layouts(ZrGpuDevice *d) {
    if (d->lit_layout)
        return;
    WGPUBindGroupLayoutEntry entries[9] = {
        WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
        WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
        WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    for (uint32_t k = 0; k < 9; k++) {
        entries[k].binding = k;
        entries[k].visibility = WGPUShaderStage_Fragment;
    }
    entries[0].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    entries[0].buffer.minBindingSize = sizeof(ZrGpuLighting);
    entries[1].buffer.type = WGPUBufferBindingType_Uniform;
    entries[1].buffer.minBindingSize = sizeof(ZrGpuShadowReceive);
    entries[2].texture.sampleType = WGPUTextureSampleType_Depth;
    entries[2].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    entries[3].texture.sampleType = WGPUTextureSampleType_Uint;
    entries[3].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    entries[4].sampler.type = WGPUSamplerBindingType_NonFiltering;
    entries[5].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    entries[5].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    entries[6].texture.sampleType = WGPUTextureSampleType_Uint;
    entries[6].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    entries[7].sampler.type = WGPUSamplerBindingType_Comparison;
    entries[8].texture.sampleType = WGPUTextureSampleType_Depth;
    entries[8].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    WGPUBindGroupLayoutDescriptor layout_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    layout_desc.entryCount = 9;
    layout_desc.entries = entries;
    if (!d->shadow_compare_sampler) {
        WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
        sd.addressModeU = sd.addressModeV = sd.addressModeW = WGPUAddressMode_ClampToEdge;
        sd.magFilter = sd.minFilter = WGPUFilterMode_Linear;
        sd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
        sd.compare = WGPUCompareFunction_Greater;
        sd.maxAnisotropy = 1;
        d->shadow_compare_sampler = wgpuDeviceCreateSampler(d->device, &sd);
    }
    d->shadow_receive_buffer =
        make_buffer(d, sizeof(ZrGpuShadowReceive), WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    d->shadow_blank = shadow_map_make(d, 1, 1);
    d->lighting_layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);
    WGPUBindGroupLayout groups[3] = {d->uniform_layout, d->texture_layout, d->lighting_layout};
    WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pl.bindGroupLayoutCount = 3;
    pl.bindGroupLayouts = groups;
    if (d->immediates) {
        pl.bindGroupLayoutCount = 2;
        pl.bindGroupLayouts = groups + 1;
        pl.immediateSize = sizeof(DrawUniform);
    }
    d->lit_layout = wgpuDeviceCreatePipelineLayout(d->device, &pl);
}

/* The program of the draws lit per pixel without extra outputs: fs_lit. */
WGPUShaderModule lit_shader(ZrGpuDevice *d) {
    if (!d->lit_shader)
        d->lit_shader = make_shader(d, lighting_source(d).c_str(), "draw lit");
    return d->lit_shader;
}

/* The bind-group layout and pipeline layouts for translucent draws that sample post-occlusion
 * ambient occlusion (ZrGpuPipelineDesc.occlude). */
void make_occlusion_layouts(ZrGpuDevice *d, bool need_lit) {
    if (!d->occlusion_layout) {
        WGPUBindGroupLayoutEntry entries[3] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
                                               WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
        for (uint32_t k = 0; k < 3; k++) {
            entries[k].binding = k;
            entries[k].visibility = WGPUShaderStage_Fragment;
        }
        entries[0].buffer.type = WGPUBufferBindingType_Uniform;
        entries[0].buffer.minBindingSize = 16;
        entries[1].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
        entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
        entries[2].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
        entries[2].texture.viewDimension = WGPUTextureViewDimension_2D;
        WGPUBindGroupLayoutDescriptor layout_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        layout_desc.entryCount = 3;
        layout_desc.entries = entries;
        d->occlusion_layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);
        d->occlusion_uniform = make_buffer(d, 16, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
        WGPUBindGroupLayout draw_groups[3] = {d->uniform_layout, d->texture_layout, d->occlusion_layout};
        WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pl.bindGroupLayoutCount = 3;
        pl.bindGroupLayouts = draw_groups;
        if (d->immediates) {
            pl.bindGroupLayoutCount = 2;
            pl.bindGroupLayouts = draw_groups + 1;
            pl.immediateSize = sizeof(DrawUniform);
        }
        d->draw_occlude_layout = wgpuDeviceCreatePipelineLayout(d->device, &pl);
    }
    if (need_lit && !d->lit_occlude_layout) {
        WGPUBindGroupLayout lit_groups[4] = {d->uniform_layout, d->texture_layout, d->lighting_layout,
                                             d->occlusion_layout};
        WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        pl.bindGroupLayoutCount = 4;
        pl.bindGroupLayouts = lit_groups;
        if (d->immediates) {
            pl.bindGroupLayoutCount = 3;
            pl.bindGroupLayouts = lit_groups + 1;
            pl.immediateSize = sizeof(DrawUniform);
        }
        d->lit_occlude_layout = wgpuDeviceCreatePipelineLayout(d->device, &pl);
    }
}

/* The occluded fragment entry point appended to draw.wgsl or lighting.wgsl, with its bind group
 * placed after the shader's existing groups. */
std::string occlusion_tail(int group, bool lit) {
    const std::string g = std::to_string(group);
    std::string tail = "\n@group(" + g + ") @binding(0) var<uniform> occ_params: vec4f;\n"
                       "@group(" + g + ") @binding(1) var occ_factor: texture_2d<f32>;\n"
                       "@group(" + g + ") @binding(2) var occ_distance: texture_2d<f32>;\n\n";
    if (lit) {
        tail += "@fragment\n"
                "fn fs_lit_occlude(in: VertexOutputs) -> @location(0) vec4f {\n"
                "    let dpdx_w = dpdx(in.world);\n"
                "    let dpdy_w = dpdy(in.world);\n"
                "    var duv_dx = vec2f(0.0);\n"
                "    var duv_dy = vec2f(0.0);\n"
                "    var dz_dx = 0.0;\n"
                "    var dz_dy = 0.0;\n"
                "    if ((draw_flags_w() & (DRAW_FLAG_HAS_PBR_RMH | DRAW_FLAG_HAS_NORMAL_MAP)) != 0u && draw_textured() != 0u) {\n"
                "        duv_dx = dpdx(in.uv);\n"
                "        duv_dy = dpdy(in.uv);\n"
                "        if ((draw_flags_w() & DRAW_FLAG_HAS_PBR_RMH) != 0u) {\n"
                "            let z_inv = 1.0 / max(in.position.w, 1e-6);\n"
                "            dz_dx = dpdx(z_inv);\n"
                "            dz_dy = dpdy(z_inv);\n"
                "        }\n"
                "    }\n"
                "    let plane = cross(dpdy_w, dpdx_w);\n"
                "    let surf = lit_prepare_surface(in, dpdx_w, dpdy_w, duv_dx, duv_dy, dz_dx, dz_dy, plane);\n"
                "    let occ = occlusion_sample(occ_factor, occ_distance, occ_params, in.position.xy, in.position.z);\n"
                "    return lit_color_surf_occ(in, surf, plane, occ);\n"
                "}\n";
    } else {
        tail += "@fragment\n"
                "fn fs_main_occlude(in: VertexOut) -> @location(0) vec4f {\n"
                "    let stage = prepare_layered(in);\n"
                "    let occ = occlusion_sample(occ_factor, occ_distance, occ_params, in.position.xy, in.position.z);\n"
                "    return finish_shaded(in, stage, occ, occ);\n"
                "}\n";
    }
    return tail;
}

WGPUShaderModule draw_occlude_shader(ZrGpuDevice *d) {
    if (!d->draw_occlude_shader) {
        const std::string source = draw_source(d) + occlusion_tail(d->immediates ? 1 : 2, false);
        d->draw_occlude_shader = make_shader(d, source.c_str(), "draw occlude");
    }
    return d->draw_occlude_shader;
}

WGPUShaderModule lit_occlude_shader(ZrGpuDevice *d) {
    if (!d->lit_occlude_shader) {
        const std::string source = lighting_source(d) + occlusion_tail(d->immediates ? 2 : 3, true);
        d->lit_occlude_shader = make_shader(d, source.c_str(), "draw lit occlude");
    }
    return d->lit_occlude_shader;
}

/* The bind-group and pipeline layout for blended effect draws that sample the pass's read-only
 * depth texture for soft-particle intersection fading (ZrGpuPipelineDesc.soft_particle). */
void make_soft_depth_layouts(ZrGpuDevice *d) {
    if (d->soft_depth_layout)
        return;
    WGPUBindGroupLayoutEntry entries[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    for (uint32_t k = 0; k < 2; k++) {
        entries[k].binding = k;
        entries[k].visibility = WGPUShaderStage_Fragment;
    }
    entries[0].buffer.type = WGPUBufferBindingType_Uniform;
    entries[0].buffer.minBindingSize = 16;
    entries[1].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor layout_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    layout_desc.entryCount = 2;
    layout_desc.entries = entries;
    d->soft_depth_layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);
    d->soft_depth_uniform = make_buffer(d, 16, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    WGPUBindGroupLayout draw_groups[3] = {d->uniform_layout, d->texture_layout, d->soft_depth_layout};
    WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pl.bindGroupLayoutCount = 3;
    pl.bindGroupLayouts = draw_groups;
    if (d->immediates) {
        pl.bindGroupLayoutCount = 2;
        pl.bindGroupLayouts = draw_groups + 1;
        pl.immediateSize = sizeof(DrawUniform);
    }
    d->draw_soft_layout = wgpuDeviceCreatePipelineLayout(d->device, &pl);
}

std::string soft_particle_tail(int group) {
    const std::string g = std::to_string(group);
    return "\n@group(" + g + ") @binding(0) var<uniform> soft_params: vec4f;\n"
           "@group(" + g + ") @binding(1) var soft_depth: texture_2d<f32>;\n\n"
           "@fragment\n"
           "fn fs_main_soft(in: VertexOut) -> @location(0) vec4f {\n"
           "    let fade = soft_particle_fade(soft_depth, soft_params, in.position.xy, in.position.z);\n"
           "    let fw = draw_flags_w();\n"
           "    let tex_flag = draw_textured();\n"
           "    if ((draw.light.y & 3u) != 0u && (fw & 3u) == 0u) {\n"
           "        let texel = texel_of(in.uv, in.position.w);\n"
           "        var texel2 = vec4f(0.0);\n"
           "        if (SECOND_LAYER && draw_second_textured() != 0u) {\n"
           "            var uv2 = in.uv2;\n"
           "            if (draw.bias.z != 0.0 || draw.bias.w != 0.0) {\n"
           "                uv2 = uv2 + draw.bias.zw / vec2f(textureDimensions(tex2));\n"
           "            }\n"
           "            texel2 = textureSample(tex2, samp2, uv2);\n"
           "        }\n"
           "        let cf = in.color.rgb * 255.0;\n"
           "        let at = select(texel.a * 255.0, texel.a * 128.0, tex_flag == 2u);\n"
           "        let whole = (fw & 4u) != 0u;\n"
           "        let hdr = (fw & 8u) != 0u;\n"
           "        var ct = texel.rgb * 255.0;\n"
           "        let luma_packed = fw >> 8u;\n"
           "        if (luma_packed != 0u && tex_flag != 0u) {\n"
           "            let w = vec3f(f32(luma_packed & 255u), f32((luma_packed >> 8u) & 255u), f32((luma_packed >> 16u) & 255u));\n"
           "            if (whole) {\n"
           "                let terms = floor(floor(ct + 0.5) * w / 128.0);\n"
           "                ct = vec3f(min(terms.r + terms.g + terms.b, 255.0));\n"
           "            } else {\n"
           "                ct = vec3f(min(dot(ct, w) / 128.0, 255.0));\n"
           "            }\n"
           "        }\n"
           "        let modes = draw_modes();\n"
           "        var layer = layer_color(cf, in.color.a * 255.0, ct, at, tex_flag != 0u, modes,\n"
           "                                draw_fog_on(), in.fog, draw_fog_rgb(), whole, hdr);\n"
           "        let alpha_aa = draw_alpha_aa();\n"
           "        if (alpha_aa != 0u) {\n"
           "            let fw_a = fwidth(layer.alpha);\n"
           "            if (fw_a > 1e-4) {\n"
           "                let threshold = select(max(f32(modes.w) - 0.5, 0.0), f32(modes.w) + 0.5, modes.z == 6u);\n"
           "                let lo = select(threshold, max(threshold - 0.5 * fw_a, 0.0), alpha_aa == 1u);\n"
           "                let hi = select(threshold + fw_a, threshold + 0.5 * fw_a, alpha_aa == 1u);\n"
           "                let cov = smoothstep(lo, hi, layer.alpha);\n"
           "                if (alpha_aa == 2u) {\n"
           "                    layer.passes = layer.passes && cov > 0.01;\n"
           "                } else {\n"
           "                    layer.passes = cov > 0.0;\n"
           "                }\n"
           "                layer.alpha = layer.alpha * cov;\n"
           "            }\n"
           "        }\n"
           "        if (DISCARDS && layer.passes == draw_atest_invert()) {\n"
           "            discard;\n"
           "        }\n"
           "        let faded_alpha = layer.alpha * fade;\n"
           "        let part = draw.light.y;\n"
           "        let factor = select(faded_alpha / 128.0, draw_fix(), (part & 4u) != 0u);\n"
           "        if (DISCARDS && (factor > 1.0) != ((part & 3u) == 2u)) {\n"
           "            discard;\n"
           "        }\n"
           "        return finish_shaded(in, LayeredStage(layer.rgb, faded_alpha, faded_alpha, texel2), vec3f(1.0), vec3f(1.0));\n"
           "    } else {\n"
           "        var color = draw_color(in);\n"
           "        if ((fw & 3u) != 0u) {\n"
           "            color = vec4f(color.rgb * fade, color.a);\n"
           "        } else if ((draw.light.y & 8u) == 0u) {\n"
           "            color = vec4f(color.rgb, color.a * fade);\n"
           "        }\n"
           "        return color;\n"
           "    }\n"
           "}\n";
}

WGPUShaderModule draw_soft_shader(ZrGpuDevice *d) {
    if (!d->draw_soft_shader) {
        const std::string source = draw_source(d) + soft_particle_tail(d->immediates ? 1 : 2);
        d->draw_soft_shader = make_shader(d, source.c_str(), "draw soft particle");
    }
    return d->draw_soft_shader;
}

/* The fragment stage of a debug view: the draw program's own computation of the pixel (texture
 * function, alpha test and its discards, fog), then the view's color. */
const char kViewTail[] = R"(
@fragment
fn fs_view(in: VertexOut) -> @location(0) vec4f {
    let uv_dx = dpdx(in.uv);
    let uv_dy = dpdy(in.uv);
    let c = draw_color(in);
    if (VIEW_MODE == 1u) {
        return vec4f(draw_fog_rgb(), c.a);
    }
    if (VIEW_MODE == 2u) {
        let brightness = dot(c.rgb, vec3f(0.299, 0.587, 0.114));
        return vec4f(draw_fog_rgb() * (0.3 + 0.7 * brightness), c.a);
    }
    if (VIEW_MODE == 3u) {
        return vec4f(1.0 / 255.0, 0.0, 0.0, 1.0);
    }
    if (VIEW_MODE == 9u) {
        let brightness = 0.3 + 0.7 * dot(c.rgb, vec3f(0.299, 0.587, 0.114));
        var level = 0.0;
        if (draw.levels.w < 0.0) {
            level = clamp(card_level_used(card_level(uv_dx, uv_dy)), 0.0, 6.0);
        } else if (draw.levels.z == 0.0) {
            return vec4f(vec3f(0.5 * brightness), c.a);
        } else {
            level = texture_level(in.position.w);
        }
        var ramp = array<vec3f, 7>(vec3f(0.0, 0.0, 1.0), vec3f(0.0, 1.0, 1.0), vec3f(0.0, 1.0, 0.0),
                                   vec3f(1.0, 1.0, 0.0), vec3f(1.0, 0.0, 0.0), vec3f(1.0, 0.0, 1.0),
                                   vec3f(1.0, 1.0, 1.0));
        let low = u32(floor(level));
        let high = min(low + 1u, 6u);
        return vec4f(mix(ramp[low], ramp[high], level - floor(level)) * brightness, c.a);
    }
    if (VIEW_MODE >= 5u) {
        let strongest = max(c.r, max(c.g, c.b));
        if ((VIEW_MODE == 6u && c.a < 2.0 / 128.0) || (VIEW_MODE == 7u && strongest < 2.0 / 255.0) ||
            (VIEW_MODE == 8u && strongest * c.a < 2.0 / 255.0)) {
            discard;
        }
        return vec4f(draw_fog_rgb(), 1.0);
    }
    return c;
}
)";

/* The program of a view, made on first use: the draw program with the view's fragment stage
 * fs_view. Null when the draw program's text has changed so that the view cannot be made from it
 * (the log says so once). */
WGPUShaderModule view_shader(ZrGpuDevice *d, int view) {
    view %= ZR_GPU_VIEW_KINDS;
    if (d->view_shaders[view])
        return d->view_shaders[view];
    std::string source = draw_source(d);
    const char *entry = "fn draw_color(in: VertexOut) -> vec4f {";
    const char *color = "let cf = in.color.rgb * 255.0;";
    const size_t entry_at = source.find(entry), color_at = source.find(color);
    if (entry_at == std::string::npos || color_at == std::string::npos) {
        static bool reported = false;
        if (!reported) {
            reported = true;
            zlog_write(log_channel(), ZLOG_ERROR, "the debug views cannot be made from the draw program");
        }
        return nullptr;
    }
    if (view == ZR_GPU_VIEW_TEXTURE_ONLY)
        source.replace(color_at, std::strlen(color), "let cf = vec3f(128.0);");
    char head[64];
    std::snprintf(head, sizeof(head), "const VIEW_MODE: u32 = %du;\n", view);
    source = head + source + kViewTail;
    d->view_shaders[view] = make_shader(d, source.c_str(), "draw view");
    return d->view_shaders[view];
}

/* The program of the passes with a set of extra outputs: the draw program with two fragment
 * stages that write the picture's color, as fs_main does, and the outputs of the set. fs_outputs
 * writes every output of the set from the vertices' ZrGpuSurface (vs_outputs), fs_zero writes zero
 * to every output. lit: the picture's color is lit per pixel (lighting.wgsl), and both stages
 * take the vertices' ZrGpuSurface. */
WGPUShaderModule output_shader(ZrGpuDevice *d, int outputs, bool lit) {
    outputs &= kOutputSets - 1;
    WGPUShaderModule &made = lit ? d->lit_output_shaders[outputs] : d->output_shaders[outputs];
    if (made)
        return made;
    static const char *const kField[ZR_GPU_OUTPUT_KINDS] = {"motion: vec2f", "normal: vec4f", "base_color: vec4f",
                                                            "id: vec2u", "reflect: vec2f", "contact: u32"};
    static const char *const kZero[ZR_GPU_OUTPUT_KINDS] = {"o.motion = vec2f(0.0);", "o.normal = vec4f(0.0);",
                                                           "o.base_color = vec4f(0.0);", "o.id = vec2u(0u);",
                                                           "o.reflect = vec2f(0.0);", "o.contact = 0u;"};
    static const char *const kValue[ZR_GPU_OUTPUT_KINDS] = {
        "o.motion = motion_of(in);", "o.normal = normal_of_perturbed(in, surf.n, facing);",
        "o.base_color = surface_class(base_color_of(in, surf.texel), in);",
        "o.id = in.id;", "o.reflect = reflect_of_roughness(in, surf.roughness);", "o.contact = draw.light.w >> 16u;"};
    static const char kLitBase[] = "o.base_color = surface_class(base_color_from(lit_base(in), surf.texel), in);";
    std::string fields = "struct Outputs {\n    @location(0) color: vec4f,\n";
    std::string zeros, values;
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++) {
        if (!(outputs & (1 << k)))
            continue;
        fields += "    @location(" + std::to_string(1 + k) + ") " + kField[k] + ",\n";
        zeros += std::string("    ") + kZero[k] + "\n";
        values += std::string("    ") + (lit && k == ZR_GPU_OUTPUT_BASE_COLOR ? kLitBase : kValue[k]) + "\n";
    }
    fields += "}\n";
    const char *const prep =
        "    let dpdx_w = dpdx(in.world);\n"
        "    let dpdy_w = dpdy(in.world);\n"
        "    var duv_dx = vec2f(0.0);\n"
        "    var duv_dy = vec2f(0.0);\n"
        "    var dz_dx = 0.0;\n"
        "    var dz_dy = 0.0;\n"
        "    if ((draw_flags_w() & (DRAW_FLAG_HAS_PBR_RMH | DRAW_FLAG_HAS_NORMAL_MAP)) != 0u && draw_textured() != 0u) {\n"
        "        duv_dx = dpdx(in.uv);\n"
        "        duv_dy = dpdy(in.uv);\n"
        "        if ((draw_flags_w() & DRAW_FLAG_HAS_PBR_RMH) != 0u) {\n"
        "            let z_inv = 1.0 / max(in.position.w, 1e-6);\n"
        "            dz_dx = dpdx(z_inv);\n"
        "            dz_dy = dpdy(z_inv);\n"
        "        }\n"
        "    }\n"
        "    let facing = cross(dpdy_w, dpdx_w);\n";
    const char *const color =
        lit ? "    let surf = lit_prepare_surface(in, dpdx_w, dpdy_w, duv_dx, duv_dy, dz_dx, dz_dy, facing);\n"
              "    o.color = lit_color_surf(in, surf, facing);\n"
            : "    let surf = draw_prepare_surface(in, dpdx_w, dpdy_w, duv_dx, duv_dy, dz_dx, dz_dy, facing);\n"
              "    o.color = draw_color_texel(VertexOut(in.position, surf.uv, in.color, in.fog, in.uv2, in.color2, in.fog2, in.q), surf.texel);\n";
    const char *const zero_color = lit ? "    o.color = lit_color(in);\n" : "    o.color = draw_color(in);\n";
    std::string source =
        (lit ? lighting_source(d) : draw_source(d)) + "\n" + fields +
        "\n@fragment\nfn fs_outputs(in: VertexOutputs) -> Outputs {\n    var o: Outputs;\n" +
        /* Screen-space derivatives and companion PBR samples run before color evaluation, whose
         * alpha test may discard, and are reused by both the picture color and extra outputs. */
        prep + color + values + "    return o;\n}\n" + "\n@fragment\nfn fs_zero(in: " + (lit ? "VertexOutputs" : "VertexOut") +
        ") -> Outputs {\n    var o: Outputs;\n" + zero_color + zeros +
        "    return o;\n}\n";
    made = make_shader(d, source.c_str(), lit ? "draw lit outputs" : "draw outputs");
    return made;
}

WGPUTextureFormat library_format(int format) {
    switch (format) {
    case ZR_GPU_FORMAT_DEPTH24_STENCIL8: return kDepthFormat;
    case ZR_GPU_FORMAT_RG16F: return WGPUTextureFormat_RG16Float;
    case ZR_GPU_FORMAT_RGBA16F: return WGPUTextureFormat_RGBA16Float;
    case ZR_GPU_FORMAT_RG32UI: return WGPUTextureFormat_RG32Uint;
    case ZR_GPU_FORMAT_RGB10A2: return WGPUTextureFormat_RGB10A2Unorm;
    case ZR_GPU_FORMAT_RG8: return WGPUTextureFormat_RG8Unorm;
    case ZR_GPU_FORMAT_R16UI: return WGPUTextureFormat_R16Uint;
    case ZR_GPU_FORMAT_BC7: return WGPUTextureFormat_BC7RGBAUnorm;
    case ZR_GPU_FORMAT_R8: return WGPUTextureFormat_R8Unorm;
    case ZR_GPU_FORMAT_BC1: return WGPUTextureFormat_BC1RGBAUnorm;
    case ZR_GPU_FORMAT_BC2: return WGPUTextureFormat_BC2RGBAUnorm;
    case ZR_GPU_FORMAT_BC3: return WGPUTextureFormat_BC3RGBAUnorm;
    case ZR_GPU_FORMAT_BC4: return WGPUTextureFormat_BC4RUnorm;
    case ZR_GPU_FORMAT_BC5: return WGPUTextureFormat_BC5RGUnorm;
    default: return kColorFormat;
    }
}

/* What a popped error scope found: 1 nothing, -1 an error, with the library's message for the
 * caller that asks for it. */
struct ScopeResult {
    int result = 0;
    std::string *reason = nullptr;
};

/* Pops the error scope pushed last and tells whether nothing failed inside it. reason, unless
 * null, takes what the library says failed, when it is still empty. */
bool scope_passed(ZrGpuDevice *d, std::string *reason = nullptr) {
    ScopeResult result;
    result.reason = reason;
    WGPUPopErrorScopeCallbackInfo callback = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
    callback.mode = WGPUCallbackMode_AllowSpontaneous;
    callback.callback = [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message, void *user,
                           void *) {
        ScopeResult *r = static_cast<ScopeResult *>(user);
        r->result = status == WGPUPopErrorScopeStatus_Success && type == WGPUErrorType_NoError ? 1 : -1;
        if (r->result < 0 && r->reason && r->reason->empty() && message.data)
            r->reason->assign(message.data, message.length == WGPU_STRLEN ? std::strlen(message.data) : message.length);
    };
    callback.userdata1 = &result;
    wgpuDevicePopErrorScope(d->device, callback);
    for (int tries = 0; result.result == 0 && tries < 1000; tries++)
        wgpuDevicePoll(d->device, true, nullptr);
    return result.result == 1;
}

/* Self-contained description of one draw render pipeline, built on the main thread so worker
 * threads can invoke wgpuDeviceCreateRenderPipeline concurrently without touching ZrGpuDevice. */
struct PreparedDrawPipeline {
    uint64_t key = 0;
    WGPUPipelineLayout layout = nullptr;
    WGPUShaderModule vertex_module = nullptr;
    const char *vertex_entry = nullptr;
    WGPUShaderModule fragment_module = nullptr;
    const char *fragment_entry = nullptr;
    WGPUBlendState blend = {};
    bool has_blend = false;
    WGPUColorTargetState targets[1 + ZR_GPU_OUTPUT_KINDS] = {};
    uint32_t target_count = 0;
    WGPUConstantEntry constants[4] = {};
    size_t constant_count = 0;
    WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
    bool has_depth = false;
    bool depth_only = false;
    bool reads_surface = false;
    bool second = false;
    bool polygon_lines = false;
    uint8_t topology = 0;
    bool lit = false;
    bool written = false;
    bool discards = false;
    DrawProgram program = {};
};

static ZrGpuPipelineDesc normalize_pipeline_desc(const ZrGpuDevice *d, const ZrGpuPipelineDesc &desc) {
    ZrGpuPipelineDesc keyed = desc;
    if (keyed.depth_only) {
        keyed.has_depth = 1;
        keyed.color_format = 0;
    } else {
        keyed.color_format = keyed.color_format ? 1 : 0;
        if (keyed.color_mask == 0) {
            keyed.blend_enable = 0;
            keyed.blend_a = keyed.blend_b = keyed.blend_c = keyed.blend_d = 0;
        }
    }
    if (keyed.second && !keyed.depth_only)
        keyed.second = static_cast<uint8_t>(1 + d->level_rule);
    return keyed;
}

static ZrGpuPipelineDesc above_part_desc(const ZrGpuPipelineDesc &base, const AbovePlan &plan, int k) {
    ZrGpuPipelineDesc desc = base;
    if (plan.count == 2 && k == 0) {
        desc.color_mask = ZR_COLOR_MASK_RGB;
        desc.depth_write = 0;
        desc.mask_write = ZR_MASK_WRITE_KEEP;
        desc.output_write = 0;
    }
    return desc;
}

static ZrGpuPipelineDesc zero_clamp_desc(const ZrGpuPipelineDesc &base) {
    ZrGpuPipelineDesc desc = base;
    desc.color_mask = ZR_COLOR_MASK_RGB;
    if (desc.depth_write && desc.depth_test == ZR_DEPTH_GREATER)
        desc.depth_test = ZR_DEPTH_EQUAL;
    desc.depth_write = 0;
    const int mask_test = desc.mask_test % 3;
    const int mask_write = desc.mask_write % 3;
    if (mask_test == ZR_MASK_TEST_SET && mask_write == ZR_MASK_WRITE_CLEAR)
        desc.mask_test = ZR_MASK_TEST_CLEAR;
    else if (mask_test == ZR_MASK_TEST_CLEAR && mask_write == ZR_MASK_WRITE_SET)
        desc.mask_test = ZR_MASK_TEST_SET;
    desc.mask_write = ZR_MASK_WRITE_KEEP;
    desc.output_write = 0;
    desc.lighting = 0;
    desc.second = 0;
    desc.dither = 0;
    desc.occlude = 0;
    desc.soft_particle = 0;
    return desc;
}

static AboveDraw zero_clamp_above_op() {
    return {WGPUBlendOperation_Max, WGPUBlendFactor_One, WGPUBlendFactor_One, form_word(0, 0, 0, 0)};
}

/* Pure thread-safe pipeline compilation from a PreparedDrawPipeline. */
static WGPURenderPipeline build_render_pipeline_handle(WGPUDevice device, const PreparedDrawPipeline &prep) {
    WGPUVertexAttribute attributes[4] = {WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
                                         WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT};
    attributes[0].format = WGPUVertexFormat_Float32x4;
    attributes[0].offset = offsetof(ZrGpuVertex, x);
    attributes[0].shaderLocation = 0;
    attributes[1].format = WGPUVertexFormat_Float32x2;
    attributes[1].offset = offsetof(ZrGpuVertex, u);
    attributes[1].shaderLocation = 1;
    attributes[2].format = WGPUVertexFormat_Unorm8x4;
    attributes[2].offset = offsetof(ZrGpuVertex, r);
    attributes[2].shaderLocation = 2;
    attributes[3].format = WGPUVertexFormat_Float32;
    attributes[3].offset = offsetof(ZrGpuVertex, fog);
    attributes[3].shaderLocation = 3;
    WGPUVertexBufferLayout vertex_layouts[2] = {WGPU_VERTEX_BUFFER_LAYOUT_INIT, WGPU_VERTEX_BUFFER_LAYOUT_INIT};
    WGPUVertexBufferLayout &vertex_layout = vertex_layouts[0];
    vertex_layout.stepMode = WGPUVertexStepMode_Vertex;
    vertex_layout.arrayStride = sizeof(ZrGpuVertex);
    vertex_layout.attributeCount = prep.depth_only ? 1u : 4u;
    vertex_layout.attributes = attributes;

    WGPUVertexAttribute surface_attributes[5] = {WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
                                                 WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
                                                 WGPU_VERTEX_ATTRIBUTE_INIT};
    static const WGPUVertexFormat surface_formats[5] = {WGPUVertexFormat_Float32x3, WGPUVertexFormat_Float32x3,
                                                        WGPUVertexFormat_Snorm16x4, WGPUVertexFormat_Unorm8x4,
                                                        WGPUVertexFormat_Uint32x2};
    static const uint64_t surface_offsets[5] = {offsetof(ZrGpuSurface, previous), offsetof(ZrGpuSurface, world),
                                                offsetof(ZrGpuSurface, normal), offsetof(ZrGpuSurface, base_color),
                                                offsetof(ZrGpuSurface, id)};
    for (uint32_t k = 0; k < 5; k++) {
        surface_attributes[k].format = surface_formats[k];
        surface_attributes[k].offset = surface_offsets[k];
        surface_attributes[k].shaderLocation = 4 + k;
    }
    vertex_layouts[1].stepMode = WGPUVertexStepMode_Vertex;
    vertex_layouts[1].arrayStride = sizeof(ZrGpuSurface);
    vertex_layouts[1].attributeCount = 5;
    vertex_layouts[1].attributes = surface_attributes;

    WGPUVertexAttribute second_attributes[3] = {WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
                                                WGPU_VERTEX_ATTRIBUTE_INIT};
    for (uint32_t k = 0; k < 3; k++) {
        second_attributes[k] = attributes[1 + k];
        second_attributes[k].shaderLocation = 9 + k;
    }
    WGPUVertexBufferLayout second_layout = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    second_layout.stepMode = WGPUVertexStepMode_Vertex;
    second_layout.arrayStride = sizeof(ZrGpuVertex);
    second_layout.attributeCount = 3;
    second_layout.attributes = second_attributes;

    WGPUColorTargetState targets[1 + ZR_GPU_OUTPUT_KINDS];
    for (uint32_t k = 0; k < prep.target_count; k++)
        targets[k] = prep.targets[k];
    if (prep.target_count > 0)
        targets[0].blend = prep.has_blend ? &prep.blend : nullptr;

    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = prep.fragment_module;
    fragment.entryPoint = sv(prep.fragment_entry);
    fragment.targetCount = prep.target_count;
    fragment.targets = targets;
    fragment.constantCount = prep.constant_count;
    fragment.constants = prep.constant_count ? prep.constants : nullptr;

    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.layout = prep.layout;
    pd.vertex.module = prep.vertex_module;
    pd.vertex.entryPoint = sv(prep.vertex_entry);
    WGPUVertexBufferLayout buffers[3] = {vertex_layouts[0], vertex_layouts[1], second_layout};
    if (!prep.reads_surface)
        buffers[1] = second_layout;
    pd.vertex.bufferCount = prep.depth_only ? 1 : (prep.reads_surface ? 2 : 1) + (prep.second ? 1 : 0);
    pd.vertex.buffers = buffers;
    WGPUPrimitiveStateExtras lines = {};
    if (prep.polygon_lines) {
        lines.chain.sType = static_cast<WGPUSType>(WGPUSType_PrimitiveStateExtras);
        lines.polygonMode = WGPUPolygonMode_Line;
        pd.primitive.nextInChain = &lines.chain;
    }
    static const WGPUPrimitiveTopology kTopology[3] = {WGPUPrimitiveTopology_TriangleList,
                                                       WGPUPrimitiveTopology_LineList, WGPUPrimitiveTopology_PointList};
    pd.primitive.topology = kTopology[prep.topology % 3];
    pd.primitive.frontFace = WGPUFrontFace_CCW;
    pd.primitive.cullMode = WGPUCullMode_None;
    pd.depthStencil = prep.has_depth ? &prep.depth : nullptr;
    pd.multisample.count = 1;
    pd.multisample.mask = 0xFFFFFFFFu;
    pd.fragment = prep.depth_only ? nullptr : &fragment;
    return wgpuDeviceCreateRenderPipeline(device, &pd);
}

/* Prepares all device-owned shaders, layouts, and descriptor fields for a draw pipeline on the main
 * thread. When p_out is non-null, fills its metadata fields too. */
static void prepare_draw_pipeline(ZrGpuDevice *d, const ZrGpuPipelineDesc &desc, const AboveDraw *above, int part,
                                  bool discards, bool plain, PreparedDrawPipeline &prep, ZrGpuPipeline *p_out) {
    prep = {};
    const bool depth_only = desc.depth_only != 0;
    const AbovePlan plan = (!above && !depth_only) ? above_plan(desc) : AbovePlan{};
    if (p_out) {
        p_out->desc = desc;
        p_out->depth_only = depth_only;
        if (!above && !depth_only)
            p_out->above_plan = plan;
    }

    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = desc.color_format ? WGPUTextureFormat_RGBA16Float : kColorFormat;
    if (!depth_only && desc.blend_enable && above) {
        prep.blend.color.operation = above->op;
        prep.blend.color.srcFactor = above->src;
        prep.blend.color.dstFactor = above->dst;
        prep.blend.alpha.operation = WGPUBlendOperation_Add;
        prep.blend.alpha.srcFactor = WGPUBlendFactor_One;
        prep.blend.alpha.dstFactor = WGPUBlendFactor_Zero;
        prep.has_blend = true;
    } else if (!depth_only && desc.blend_enable) {
        if (!map_blend(desc, &prep.blend)) {
            if (p_out)
                zlog_write(log_channel(), ZLOG_WARN, "blend (%d - %d) * %d + %d has no exact state, approximated",
                           desc.blend_a, desc.blend_b, desc.blend_c, desc.blend_d);
        } else if (!plan.exact && p_out) {
            zlog_write(log_channel(), ZLOG_WARN,
                       "blend (%d - %d) * %d + %d has no exact state for factors above 1.0, approximated",
                       desc.blend_a, desc.blend_b, desc.blend_c, desc.blend_d);
        }
        prep.has_blend = true;
        if (p_out)
            p_out->uses_constant = desc.blend_c % 4 == ZR_SEL_FIX;
    }
    if (p_out && !depth_only && desc.color_format != 0 && desc.blend_enable &&
        (desc.color_mask & ZR_COLOR_MASK_RGB) != 0 &&
        (prep.blend.color.operation == WGPUBlendOperation_ReverseSubtract ||
         prep.blend.color.operation == WGPUBlendOperation_Subtract))
        p_out->needs_zero_clamp = true;
    target.writeMask = WGPUColorWriteMask_None;
    if (desc.color_mask & ZR_COLOR_MASK_RGB)
        target.writeMask |= WGPUColorWriteMask_Red | WGPUColorWriteMask_Green | WGPUColorWriteMask_Blue;
    if (desc.color_mask & ZR_COLOR_MASK_ALPHA)
        target.writeMask |= WGPUColorWriteMask_Alpha;

    WGPUShaderModule module = d->draw_shader;
    const char *vertex_entry = depth_only ? "vs_depth" : "vs_main", *fragment_entry = "fs_main";
    if (!depth_only && desc.view != ZR_GPU_VIEW_NONE) {
        if (WGPUShaderModule view = view_shader(d, desc.view)) {
            module = view;
            fragment_entry = "fs_view";
        }
    }
    /* The extra outputs: one target per kind at 1 + kind, none where the pass has no output of
     * that kind. A draw that writes none of them keeps the plain program, whose color stage has
     * no output for them, with their write masks empty. */
    const int outputs = !depth_only && desc.view == ZR_GPU_VIEW_NONE ? desc.outputs & (kOutputSets - 1) : 0;
    const int written = desc.output_write & outputs;
    const bool motion = written && desc.output_source == ZR_GPU_OUTPUT_VERTEX;
    /* A draw lit per pixel reads its vertices' ZrGpuSurface whatever it writes. */
    const bool lit = !depth_only && desc.lighting && desc.view == ZR_GPU_VIEW_NONE;
    const bool occlude = !depth_only && desc.occlude && desc.view == ZR_GPU_VIEW_NONE && !written;
    const bool soft_particle = !depth_only && desc.soft_particle && desc.view == ZR_GPU_VIEW_NONE && !written && !lit &&
                               !occlude && !desc.depth_write;
    if (lit)
        make_lighting_layouts(d);
    if (occlude)
        make_occlusion_layouts(d, lit);
    if (soft_particle)
        make_soft_depth_layouts(d);

    prep.targets[0] = target;
    prep.target_count = 1;
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++) {
        if (!(outputs & (1 << k)))
            continue;
        while (prep.target_count < static_cast<uint32_t>(1 + k)) {
            prep.targets[prep.target_count] = WGPU_COLOR_TARGET_STATE_INIT;
            prep.targets[prep.target_count].format = WGPUTextureFormat_Undefined;
            prep.targets[prep.target_count].writeMask = WGPUColorWriteMask_None;
            prep.target_count++;
        }
        WGPUColorTargetState &t = prep.targets[prep.target_count++];
        t = WGPU_COLOR_TARGET_STATE_INIT;
        t.format = library_format(zr_gpu_output_format(k));
        t.writeMask = (written & (1 << k)) ? WGPUColorWriteMask_All : WGPUColorWriteMask_None;
    }

    WGPUShaderModule fragment_module = module;
    const bool reads_surface = !depth_only && (motion || lit);
    const bool second = !depth_only && desc.second && desc.view == ZR_GPU_VIEW_NONE;
    if (!depth_only) {
        if (written) {
            fragment_module = output_shader(d, outputs, lit);
            fragment_entry = motion ? "fs_outputs" : "fs_zero";
            /* Both stages from the one program. */
            module = fragment_module;
            if (motion || lit)
                vertex_entry = "vs_outputs";
        } else if (lit) {
            fragment_module = module = occlude ? lit_occlude_shader(d) : lit_shader(d);
            fragment_entry = occlude ? "fs_lit_occlude" : "fs_lit";
            vertex_entry = "vs_outputs";
        } else if (occlude) {
            fragment_module = module = draw_occlude_shader(d);
            fragment_entry = "fs_main_occlude";
        } else if (soft_particle) {
            fragment_module = module = draw_soft_shader(d);
            fragment_entry = "fs_main_soft";
        }
        if (second)
            vertex_entry = reads_surface ? "vs_outputs_second" : "vs_second";
        if (plain)
            fragment_entry = "fs_plain";
    }
    const double level_rule = desc.second ? desc.second - 1 : 0;
    const bool eff_discards = !depth_only && (discards || desc.view != ZR_GPU_VIEW_NONE);
    for (int k = 0; k < 4; k++)
        prep.constants[k] = WGPU_CONSTANT_ENTRY_INIT;
    prep.constant_count = 0;
    if (second) {
        prep.constants[prep.constant_count].key = sv("SECOND_LAYER");
        prep.constants[prep.constant_count++].value = 1.0;
        prep.constants[prep.constant_count].key = sv("LEVEL_RULE");
        prep.constants[prep.constant_count++].value = level_rule;
    }
    if (!depth_only && !eff_discards) {
        prep.constants[prep.constant_count].key = sv("DISCARDS");
        prep.constants[prep.constant_count++].value = 0.0;
    }
    if (!depth_only && desc.dither && desc.view == ZR_GPU_VIEW_NONE) {
        prep.constants[prep.constant_count].key = sv("DITHER");
        prep.constants[prep.constant_count++].value = 1.0;
    }

    prep.program.vertex_module = module;
    prep.program.vertex_entry = vertex_entry;
    if (!depth_only) {
        prep.program.fragment_module = fragment_module;
        prep.program.fragment_entry = fragment_entry;
        prep.program.second = second ? 1 : 0;
        prep.program.level_rule = second ? static_cast<uint8_t>(level_rule) : 0;
        prep.program.discards = eff_discards ? 1 : 0;
        prep.program.dither = desc.dither && desc.view == ZR_GPU_VIEW_NONE ? 1 : 0;
    }

    prep.has_depth = depth_only || desc.has_depth != 0;
    prep.depth = WGPU_DEPTH_STENCIL_STATE_INIT;
    if (prep.has_depth) {
        static const WGPUCompareFunction kCompare[5] = {WGPUCompareFunction_Always, WGPUCompareFunction_GreaterEqual,
                                                        WGPUCompareFunction_Greater, WGPUCompareFunction_Never,
                                                        WGPUCompareFunction_Equal};
        prep.depth.format = kDepthFormat;
        prep.depth.depthCompare = kCompare[desc.depth_test % 5];
        prep.depth.depthWriteEnabled = desc.depth_write ? WGPUOptionalBool_True : WGPUOptionalBool_False;
        /* The mask bit is bit 0 of the stencil buffer. A test fixes the reference, so a
         * write of the opposite value flips the bit instead of replacing it. */
        WGPUStencilFaceState face = {};
        face.compare = WGPUCompareFunction_Always;
        face.failOp = WGPUStencilOperation_Keep;
        face.depthFailOp = WGPUStencilOperation_Keep;
        face.passOp = WGPUStencilOperation_Keep;
        int test = desc.mask_test % 3, write = desc.mask_write % 3;
        uint32_t stencil_ref = 0;
        if (test != ZR_MASK_TEST_OFF) {
            face.compare = WGPUCompareFunction_Equal;
            stencil_ref = test == ZR_MASK_TEST_SET ? 1 : 0;
            bool writes_opposite = (test == ZR_MASK_TEST_SET && write == ZR_MASK_WRITE_CLEAR) ||
                                   (test == ZR_MASK_TEST_CLEAR && write == ZR_MASK_WRITE_SET);
            if (writes_opposite)
                face.passOp = WGPUStencilOperation_Invert;
        } else if (write != ZR_MASK_WRITE_KEEP) {
            face.passOp = WGPUStencilOperation_Replace;
            stencil_ref = write == ZR_MASK_WRITE_SET ? 1 : 0;
        }
        if (p_out) {
            p_out->stencil_reference = stencil_ref;
            p_out->uses_reference =
                face.compare != WGPUCompareFunction_Always || face.passOp == WGPUStencilOperation_Replace;
        }
        prep.depth.stencilFront = face;
        prep.depth.stencilBack = face;
        prep.depth.stencilReadMask = 1;
        prep.depth.stencilWriteMask = face.passOp != WGPUStencilOperation_Keep ? 1 : 0;
    }

    if (p_out) {
        p_out->reads_surface = reads_surface;
        p_out->lit = lit;
        p_out->occlude = occlude;
        p_out->soft_particle = soft_particle;
        p_out->second = second;
        p_out->discards = eff_discards;
    }

    prep.layout = depth_only    ? d->depth_layout
                  : lit         ? (occlude ? d->lit_occlude_layout : d->lit_layout)
                  : occlude     ? d->draw_occlude_layout
                  : soft_particle ? d->draw_soft_layout
                                  : d->draw_layout;
    prep.vertex_module = module;
    prep.vertex_entry = vertex_entry;
    prep.fragment_module = fragment_module;
    prep.fragment_entry = fragment_entry;
    prep.depth_only = depth_only;
    prep.reads_surface = reads_surface;
    prep.second = second;
    prep.polygon_lines = desc.polygon_lines && d->polygon_lines && desc.topology % 3 == ZR_TOPOLOGY_TRIANGLES;
    prep.topology = desc.topology;
    prep.lit = lit;
    prep.written = written != 0;
    prep.discards = eff_discards;
    prep.key = pipeline_handle_key(desc, part, eff_discards, plain);
}

/* A pipeline of a state, or with above the draw number part (1 or 2) of the pixels whose blend
 * factor is above 1.0. */
ZrGpuPipeline *create_pipeline(ZrGpuDevice *d, const ZrGpuPipelineDesc &desc, const AboveDraw *above = nullptr,
                               int part = 0, bool discards = true, bool plain = false) {
    ZrGpuPipeline *p = new ZrGpuPipeline();
    PreparedDrawPipeline prep;
    prepare_draw_pipeline(d, desc, above, part, discards, plain, prep, p);

    const bool new_program = std::find(d->programs.begin(), d->programs.end(), prep.program) == d->programs.end();
    if (new_program)
        d->programs.push_back(prep.program);
    const bool timed = new_program && zlog_enabled(log_channel(), ZLOG_DEBUG);
    const auto program_start = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();

    auto it = d->handles.find(prep.key);
    bool built_handle = false;
    const auto handle_start =
        (it == d->handles.end() && zlog_enabled(log_channel(), ZLOG_DEBUG)) ? std::chrono::steady_clock::now()
                                                                            : std::chrono::steady_clock::time_point();
    if (it != d->handles.end()) {
        p->pipeline = it->second;
    } else if (desc.view != ZR_GPU_VIEW_NONE || desc.polygon_lines) {
        /* A pipeline of the debug views that the device cannot build is left out (null), so that
         * the views skip its draws instead of failing the frame. */
        wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
        WGPURenderPipeline pipeline = build_render_pipeline_handle(d->device, prep);
        if (!scope_passed(d) && pipeline) {
            wgpuRenderPipelineRelease(pipeline);
            pipeline = nullptr;
            zlog_write(log_channel(), ZLOG_WARN, "a debug view of the picture cannot be drawn on this device");
        }
        p->pipeline = pipeline;
        if (pipeline)
            d->handles[prep.key] = pipeline;
        built_handle = true;
    } else {
        const bool told = zlog_enabled(log_channel(), ZLOG_DEBUG);
        const auto start = told ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
        p->pipeline = build_render_pipeline_handle(d->device, prep);
        d->handles[prep.key] = p->pipeline;
        built_handle = true;
        /* The states made while the game runs are those that zr_gpu_warm_draw_programs leaves out: each can cost a
         * phone seconds the first time. */
        if (told)
            zlog_write(log_channel(), ZLOG_DEBUG,
                       "draw state made in %.1f ms: blend %d %d%d%d%d depth %d %d mask %d %d color %d top %d has %d out %d %d %d "
                       "lit %d second %d dither %d occlude %d format %d soft %d part %d discards %d plain %d",
                       std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(),
                       desc.blend_enable, desc.blend_a, desc.blend_b, desc.blend_c, desc.blend_d, desc.depth_test,
                       desc.depth_write, desc.mask_test, desc.mask_write, desc.color_mask, desc.topology, desc.has_depth,
                       desc.outputs, desc.output_write, desc.output_source, desc.lighting, desc.second, desc.dither,
                       desc.occlude, desc.color_format, desc.soft_particle, part, discards ? 1 : 0, plain ? 1 : 0);
    }
    if (timed)
        zlog_write(log_channel(), ZLOG_DEBUG, "draw program %zu built in %.1f ms: %s, %s%s%s%s%s%s", d->programs.size(),
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - program_start).count(),
                   prep.vertex_entry, p->depth_only ? "no fragment stage" : prep.fragment_entry, prep.lit ? ", lit" : "",
                   p->second ? ", second layer" : "", prep.written ? ", extra outputs" : "",
                   prep.program.dither ? ", dithered" : "", p->discards || p->depth_only ? "" : ", no discards");
    else if (built_handle && zlog_enabled(log_channel(), ZLOG_DEBUG))
        zlog_write(log_channel(), ZLOG_DEBUG,
                   "draw pipeline %zu built in %.1f ms: fmt=%u topo=%u mask=0x%x hd=%u dt=%u dw=%u mt=%u mw=%u "
                   "bl=%u(%u,%u,%u,%u) lit=%u sec=%u out=0x%x ow=0x%x os=%u occ=%u soft=%u dith=%u part=%d disc=%d",
                   d->handles.size(),
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - handle_start).count(),
                   desc.color_format, desc.topology, desc.color_mask, desc.has_depth, desc.depth_test, desc.depth_write,
                   desc.mask_test, desc.mask_write, desc.blend_enable, desc.blend_a, desc.blend_b, desc.blend_c,
                   desc.blend_d, desc.lighting, desc.second, desc.outputs, desc.output_write, desc.output_source,
                   desc.occlude, desc.soft_particle, desc.dither, part, prep.discards ? 1 : 0);
    return p;
}

/* The modules, layouts and buffers that create_pipeline makes for the first pipeline that needs
 * them and keeps on the device: the programs of the sets of extra outputs, of the lit draws, of
 * the draws that read the occlusion and of the soft particles, with the layouts and the uniform
 * buffers of the last two. (The layouts of the lighting are not among them: a pipeline is lit only
 * after zr_gpu_lighting_supported made them.) zr_gpu_warm_draw_programs notes them before a
 * pipeline and gives those that a failed one made back (lazy_draw_forget). */
struct LazyDraw {
    WGPUShaderModule output_shaders[kOutputSets] = {}, lit_output_shaders[kOutputSets] = {};
    WGPUShaderModule lit_shader = nullptr, draw_occlude_shader = nullptr, lit_occlude_shader = nullptr,
                     draw_soft_shader = nullptr;
    WGPUBindGroupLayout occlusion_layout = nullptr, soft_depth_layout = nullptr;
    WGPUPipelineLayout draw_occlude_layout = nullptr, lit_occlude_layout = nullptr, draw_soft_layout = nullptr;
    WGPUBuffer occlusion_uniform = nullptr, soft_depth_uniform = nullptr;
};

LazyDraw lazy_draw_objects(const ZrGpuDevice *d) {
    LazyDraw made;
    for (int set = 0; set < kOutputSets; set++) {
        made.output_shaders[set] = d->output_shaders[set];
        made.lit_output_shaders[set] = d->lit_output_shaders[set];
    }
    made.lit_shader = d->lit_shader;
    made.draw_occlude_shader = d->draw_occlude_shader;
    made.lit_occlude_shader = d->lit_occlude_shader;
    made.draw_soft_shader = d->draw_soft_shader;
    made.occlusion_layout = d->occlusion_layout;
    made.soft_depth_layout = d->soft_depth_layout;
    made.draw_occlude_layout = d->draw_occlude_layout;
    made.lit_occlude_layout = d->lit_occlude_layout;
    made.draw_soft_layout = d->draw_soft_layout;
    made.occlusion_uniform = d->occlusion_uniform;
    made.soft_depth_uniform = d->soft_depth_uniform;
    return made;
}

/* Releases the objects of LazyDraw that the device has and before lacks, and forgets them, so
 * that the next pipeline that needs one makes it again: one that the library refused would
 * otherwise stay, and fail every later pipeline with an error that names only an invalid object.
 * Nothing else holds them yet: the pipeline they were made for is gone. */
void lazy_draw_forget(ZrGpuDevice *d, const LazyDraw &before) {
    auto forget = [](auto &now, auto was, auto release) {
        if (now && !was) {
            release(now);
            now = nullptr;
        }
    };
    for (int set = 0; set < kOutputSets; set++) {
        forget(d->output_shaders[set], before.output_shaders[set], wgpuShaderModuleRelease);
        forget(d->lit_output_shaders[set], before.lit_output_shaders[set], wgpuShaderModuleRelease);
    }
    forget(d->lit_shader, before.lit_shader, wgpuShaderModuleRelease);
    forget(d->draw_occlude_shader, before.draw_occlude_shader, wgpuShaderModuleRelease);
    forget(d->lit_occlude_shader, before.lit_occlude_shader, wgpuShaderModuleRelease);
    forget(d->draw_soft_shader, before.draw_soft_shader, wgpuShaderModuleRelease);
    forget(d->draw_occlude_layout, before.draw_occlude_layout, wgpuPipelineLayoutRelease);
    forget(d->lit_occlude_layout, before.lit_occlude_layout, wgpuPipelineLayoutRelease);
    forget(d->draw_soft_layout, before.draw_soft_layout, wgpuPipelineLayoutRelease);
    forget(d->occlusion_layout, before.occlusion_layout, wgpuBindGroupLayoutRelease);
    forget(d->soft_depth_layout, before.soft_depth_layout, wgpuBindGroupLayoutRelease);
    forget(d->occlusion_uniform, before.occlusion_uniform, wgpuBufferRelease);
    forget(d->soft_depth_uniform, before.soft_depth_uniform, wgpuBufferRelease);
}

int present_mode_of(WGPUPresentMode mode) {
    switch (mode) {
    case WGPUPresentMode_Fifo: return ZR_GPU_PRESENT_FIFO;
    case WGPUPresentMode_FifoRelaxed: return ZR_GPU_PRESENT_FIFO_RELAXED;
    case WGPUPresentMode_Mailbox: return ZR_GPU_PRESENT_MAILBOX;
    case WGPUPresentMode_Immediate: return ZR_GPU_PRESENT_IMMEDIATE;
    default: return -1;
    }
}

WGPUPresentMode library_present_mode(int mode) {
    switch (mode) {
    case ZR_GPU_PRESENT_FIFO_RELAXED: return WGPUPresentMode_FifoRelaxed;
    case ZR_GPU_PRESENT_MAILBOX: return WGPUPresentMode_Mailbox;
    case ZR_GPU_PRESENT_IMMEDIATE: return WGPUPresentMode_Immediate;
    default: return WGPUPresentMode_Fifo;
    }
}

void configure_surface(ZrGpuDevice *d) {
    if (!d->surface || d->surface_width <= 0 || d->surface_height <= 0)
        return;
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    wgpuSurfaceGetCapabilities(d->surface, d->adapter, &caps);
    /* The game target holds display-ready values, so a format without a transfer curve is wanted.
     * When HDR / wide color is requested and offered by the surface, prefer RGBA16Float (extended
     * linear scRGB HDR), then RGB10A2Unorm (10-bit precision), falling back to 8-bit SDR. */
    const bool want_hdr = d->hdr_mode == ZR_HDR_ON || (d->hdr_mode == ZR_HDR_AUTO && d->hdr_display);
    WGPUTextureFormat format = caps.formatCount > 0 ? caps.formats[0] : WGPUTextureFormat_BGRA8Unorm;
    bool found = false;
    if (want_hdr) {
        for (size_t i = 0; i < caps.formatCount; i++) {
            if (caps.formats[i] == WGPUTextureFormat_RGBA16Float) {
                format = WGPUTextureFormat_RGBA16Float;
                found = true;
                break;
            }
        }
        if (!found) {
            for (size_t i = 0; i < caps.formatCount; i++) {
                if (caps.formats[i] == WGPUTextureFormat_RGB10A2Unorm) {
                    format = WGPUTextureFormat_RGB10A2Unorm;
                    found = true;
                    break;
                }
            }
        }
    }
    if (!found) {
        for (size_t i = 0; i < caps.formatCount; i++) {
            if (caps.formats[i] == WGPUTextureFormat_BGRA8Unorm || caps.formats[i] == WGPUTextureFormat_RGBA8Unorm) {
                format = caps.formats[i];
                break;
            }
        }
    }
    int available[8];
    int available_count = 0;
    for (size_t i = 0; i < caps.presentModeCount && available_count < 8; i++) {
        int m = present_mode_of(caps.presentModes[i]);
        if (m >= 0)
            available[available_count++] = m;
    }
    wgpuSurfaceCapabilitiesFreeMembers(caps);
    int chosen = zr_gpu_present_mode_choose(d->vsync, available, available_count);
    if (chosen != d->present_mode)
        zlog_write(log_channel(), ZLOG_INFO, "present mode %s", zr_gpu_present_mode_name(chosen));
    d->present_mode = chosen;
    WGPUPresentMode mode = library_present_mode(chosen);

    const bool format_changed = format != d->surface_format;
    if (format_changed) {
        if (format == WGPUTextureFormat_RGBA16Float)
            zlog_write(log_channel(), ZLOG_INFO, "surface format RGBA16Float (scRGB HDR, paper white %.0f nits)",
                       static_cast<double>(d->hdr_paper_white));
        else if (format == WGPUTextureFormat_RGB10A2Unorm)
            zlog_write(log_channel(), ZLOG_INFO,
                       "surface format RGB10A2Unorm (10-bit SDR; scRGB HDR unavailable on this surface)");
        else if (want_hdr)
            zlog_write(log_channel(), ZLOG_INFO,
                       "HDR requested but surface offers no HDR or 10-bit format, using 8-bit SDR");
        else if (d->surface_format == WGPUTextureFormat_RGBA16Float ||
                 d->surface_format == WGPUTextureFormat_RGB10A2Unorm)
            zlog_write(log_channel(), ZLOG_INFO, "surface format 8-bit SDR");
    }
    d->surface_format = format;
    WGPUSurfaceConfiguration config = WGPU_SURFACE_CONFIGURATION_INIT;
    WGPUSurfaceConfigurationExtras extras = {};
    /* On a phone one picture more waits for the screen with vsync too: it covers for a single late one, as when the
     * system takes a core away. ZOHAR_FRAME_LATENCY=1 to 4 overrides it, 0 for the library's own. */
    int latency = chosen != ZR_GPU_PRESENT_FIFO || zr_phone_ways() ? 3 : 0;
    if (const char *env = std::getenv("ZOHAR_FRAME_LATENCY"))
        latency = std::clamp(std::atoi(env), 0, 4);
    if (latency > 0) {
        extras.chain.sType = static_cast<WGPUSType>(WGPUSType_SurfaceConfigurationExtras);
        extras.desiredMaximumFrameLatency = static_cast<uint32_t>(latency);
        config.nextInChain = &extras.chain;
    }
    config.device = d->device;
    config.format = format;
    config.usage = WGPUTextureUsage_RenderAttachment;
    config.width = static_cast<uint32_t>(d->surface_width);
    config.height = static_cast<uint32_t>(d->surface_height);
    config.alphaMode = WGPUCompositeAlphaMode_Auto;
    config.presentMode = mode;
    if (d->surface_configured) {
        /* Wait for in-flight frames before reconfiguring the swapchain (required on Vulkan). */
        wgpuDevicePoll(d->device, true, nullptr);
        d->frames_in_flight.clear();
    }
    wgpuSurfaceConfigure(d->surface, &config);
    d->surface_configured = true;
    d->hdr_active.store(format == WGPUTextureFormat_RGBA16Float, std::memory_order_relaxed);

    if (format_changed || !d->blit_pipeline) {
        if (d->blit_pipeline)
            wgpuRenderPipelineRelease(d->blit_pipeline);
        if (d->ui_pipeline)
            wgpuRenderPipelineRelease(d->ui_pipeline);
        WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
        target.format = format;
        target.writeMask = WGPUColorWriteMask_All;
        WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
        fragment.module = d->present_shader;
        fragment.entryPoint = sv("fs_blit");
        fragment.targetCount = 1;
        fragment.targets = &target;
        WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        pd.layout = d->blit_layout;
        pd.vertex.module = d->present_shader;
        pd.vertex.entryPoint = sv("vs_blit");
        pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        pd.primitive.cullMode = WGPUCullMode_None;
        pd.multisample.count = 1;
        pd.multisample.mask = 0xFFFFFFFFu;
        pd.fragment = &fragment;
        d->blit_pipeline = wgpuDeviceCreateRenderPipeline(d->device, &pd);

        WGPUVertexAttribute attributes[3] = {WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
                                             WGPU_VERTEX_ATTRIBUTE_INIT};
        attributes[0].format = WGPUVertexFormat_Float32x2;
        attributes[0].offset = offsetof(ZrGpuUiVertex, x);
        attributes[0].shaderLocation = 0;
        attributes[1].format = WGPUVertexFormat_Float32x2;
        attributes[1].offset = offsetof(ZrGpuUiVertex, u);
        attributes[1].shaderLocation = 1;
        attributes[2].format = WGPUVertexFormat_Unorm8x4;
        attributes[2].offset = offsetof(ZrGpuUiVertex, color);
        attributes[2].shaderLocation = 2;
        WGPUVertexBufferLayout vertex_layout = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
        vertex_layout.stepMode = WGPUVertexStepMode_Vertex;
        vertex_layout.arrayStride = sizeof(ZrGpuUiVertex);
        vertex_layout.attributeCount = 3;
        vertex_layout.attributes = attributes;
        WGPUBlendState blend = {};
        blend.color.operation = WGPUBlendOperation_Add;
        blend.color.srcFactor = WGPUBlendFactor_SrcAlpha;
        blend.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
        blend.alpha.operation = WGPUBlendOperation_Add;
        blend.alpha.srcFactor = WGPUBlendFactor_One;
        blend.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
        target.blend = &blend;
        fragment.entryPoint = sv("fs_ui");
        pd.layout = d->ui_layout;
        pd.vertex.entryPoint = sv("vs_ui");
        pd.vertex.bufferCount = 1;
        pd.vertex.buffers = &vertex_layout;
        d->ui_pipeline = wgpuDeviceCreateRenderPipeline(d->device, &pd);
    }
}

void create_shared_objects(ZrGpuDevice *d) {
    /* With immediate data, the same program with its parameter block as immediate data and the
     * texture in the first group. */
    d->draw_shader = make_shader(d, draw_source(d).c_str(), "draw");
    d->present_shader = make_shader(d, (std::string(zr_gpu_shader_area) + zr_gpu_shader_present).c_str(), "present");

    WGPUBindGroupLayoutEntry uniform_entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    uniform_entry.binding = 0;
    uniform_entry.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    uniform_entry.buffer.type = WGPUBufferBindingType_Uniform;
    uniform_entry.buffer.hasDynamicOffset = true;
    uniform_entry.buffer.minBindingSize = sizeof(DrawUniform);
    WGPUBindGroupLayoutDescriptor layout_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    layout_desc.entryCount = 1;
    layout_desc.entries = &uniform_entry;
    d->uniform_layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);

    uniform_entry.buffer.hasDynamicOffset = false;
    uniform_entry.buffer.minBindingSize = 16;
    d->ui_uniform_layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);
    uniform_entry.binding = 1; /* beside the overlay's block at 0 in the same shader */
    uniform_entry.visibility = WGPUShaderStage_Fragment;
    uniform_entry.buffer.minBindingSize = sizeof(BlitUniform);
    d->blit_uniform_layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);

    /* A draw's texture and sampler, those of its second layer (ZrGpuPipelineDesc.second, white
     * where none), and optional linear PBR companion maps (normal_tex, pbr_rmh_tex, 1x1 fallbacks
     * where none). */
    WGPUBindGroupLayoutEntry texture_entries[6] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
                                                   WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
                                                   WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    for (uint32_t k = 0; k < 4; k += 2) {
        texture_entries[k].binding = k;
        texture_entries[k].visibility = WGPUShaderStage_Fragment;
        texture_entries[k].texture.sampleType = WGPUTextureSampleType_Float;
        texture_entries[k].texture.viewDimension = WGPUTextureViewDimension_2D;
        texture_entries[k + 1].binding = k + 1;
        texture_entries[k + 1].visibility = WGPUShaderStage_Fragment;
        texture_entries[k + 1].sampler.type = WGPUSamplerBindingType_Filtering;
    }
    for (uint32_t k = 4; k < 6; k++) {
        texture_entries[k].binding = k;
        texture_entries[k].visibility = WGPUShaderStage_Fragment;
        texture_entries[k].texture.sampleType = WGPUTextureSampleType_Float;
        texture_entries[k].texture.viewDimension = WGPUTextureViewDimension_2D;
    }
    layout_desc.entryCount = 6;
    layout_desc.entries = texture_entries;
    d->texture_layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);

    WGPUBindGroupLayout draw_groups[2] = {d->uniform_layout, d->texture_layout};
    WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pl.bindGroupLayoutCount = 2;
    pl.bindGroupLayouts = draw_groups;
    if (d->immediates) {
        pl.bindGroupLayoutCount = 1;
        pl.bindGroupLayouts = &d->texture_layout;
        pl.immediateSize = sizeof(DrawUniform);
    }
    d->draw_layout = wgpuDeviceCreatePipelineLayout(d->device, &pl);
    WGPUPipelineLayoutDescriptor depth_pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    if (d->immediates) {
        depth_pl.bindGroupLayoutCount = 0;
        depth_pl.bindGroupLayouts = nullptr;
        depth_pl.immediateSize = sizeof(DrawUniform);
    } else {
        depth_pl.bindGroupLayoutCount = 1;
        depth_pl.bindGroupLayouts = &d->uniform_layout;
    }
    d->depth_layout = wgpuDeviceCreatePipelineLayout(d->device, &depth_pl);
    pl.immediateSize = 0;
    WGPUBindGroupLayout blit_groups[2] = {d->texture_layout, d->blit_uniform_layout};
    pl.bindGroupLayoutCount = 2;
    pl.bindGroupLayouts = blit_groups;
    d->blit_layout = wgpuDeviceCreatePipelineLayout(d->device, &pl);
    WGPUBindGroupLayout ui_groups[2] = {d->texture_layout, d->ui_uniform_layout};
    pl.bindGroupLayoutCount = 2;
    pl.bindGroupLayouts = ui_groups;
    d->ui_layout = wgpuDeviceCreatePipelineLayout(d->device, &pl);

    for (int i = 0; i < kSamplerLevels; i++)
        sampler_of(d, i);

    d->white = zr_gpu_texture_create(d, 1, 1, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
    const uint8_t white_pixel[4] = {255, 255, 255, 255};
    zr_gpu_texture_write(d, d->white, 0, 0, 1, 1, white_pixel);
    d->default_normal = zr_gpu_texture_create(d, 1, 1, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
    const uint8_t flat_normal[4] = {128, 128, 255, 255};
    zr_gpu_texture_write(d, d->default_normal, 0, 0, 1, 1, flat_normal);
    d->default_pbr_rmh = zr_gpu_texture_create(d, 1, 1, ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
    const uint8_t default_rmh[4] = {255, 0, 255, 0};
    zr_gpu_texture_write(d, d->default_pbr_rmh, 0, 0, 1, 1, default_rmh);

    d->ui_uniform_buffer = make_buffer(d, 16, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    WGPUBindGroupEntry entry = WGPU_BIND_GROUP_ENTRY_INIT;
    entry.binding = 0;
    entry.buffer = d->ui_uniform_buffer;
    entry.size = 16;
    WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    group_desc.layout = d->ui_uniform_layout;
    group_desc.entryCount = 1;
    group_desc.entries = &entry;
    d->ui_uniform_group = wgpuDeviceCreateBindGroup(d->device, &group_desc);

    d->blit_uniform_buffer = make_buffer(d, sizeof(BlitUniform), WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    entry.binding = 1;
    entry.buffer = d->blit_uniform_buffer;
    entry.size = sizeof(BlitUniform);
    group_desc.layout = d->blit_uniform_layout;
    d->blit_uniform_group = wgpuDeviceCreateBindGroup(d->device, &group_desc);
}

void on_span_map(WGPUMapAsyncStatus status, WGPUStringView, void *user, void *) {
    static_cast<SpanSlot *>(user)->state.store(status == WGPUMapAsyncStatus_Success ? 2 : 3);
}

void on_readback_map(WGPUMapAsyncStatus status, WGPUStringView, void *user, void *) {
    static_cast<ReadbackSlot *>(user)->state.store(status == WGPUMapAsyncStatus_Success ? 2 : 3);
}

void on_timing_map(WGPUMapAsyncStatus status, WGPUStringView, void *user, void *) {
    static_cast<TimingSlot *>(user)->state.store(status == WGPUMapAsyncStatus_Success ? 2 : 3);
}

/* Wall time of the frame's phases on the calling thread (the optional bench summary, ZOHAR_BENCH=1):
 * encoding, asking the window for its picture, the queue submit, the present call and the wait
 * for the device in end_frame. Timed only after zr_gpu_set_phase_timing turned it on; otherwise a
 * timer reads no clock. */
std::atomic<bool> g_phase_timing{false};
std::atomic<uint64_t> g_phase_ns[ZR_GPU_PHASES];
struct PhaseTimer {
    int phase;
    bool on = g_phase_timing.load(std::memory_order_relaxed);
    std::chrono::steady_clock::time_point t0 =
        on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    /* The hints to the system (zp_perf_hint.h) count the thread's work without its waits for the device and the
     * screen. A present waits as well: Android holds it until the picture before is drawn. */
    uint64_t wait = 0;
    explicit PhaseTimer(int p) : phase(p) {
        if (p == ZR_GPU_PHASE_ACQUIRE || p == ZR_GPU_PHASE_PRESENT || p == ZR_GPU_PHASE_WAIT)
            wait = zp_perf_hint_wait_begin();
    }
    ~PhaseTimer() {
        zp_perf_hint_wait_end(wait);
        if (!on)
            return;
        const auto taken = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0);
        g_phase_ns[phase].fetch_add(static_cast<uint64_t>(taken.count()), std::memory_order_relaxed);
    }
};

void submit(ZrGpuDevice *d, WGPUCommandEncoder encoder) {
    WGPUCommandBuffer buffer;
    {
        PhaseTimer finishing(ZR_GPU_PHASE_FINISH);
        buffer = wgpuCommandEncoderFinish(encoder, nullptr);
    }
    PhaseTimer timer(ZR_GPU_PHASE_SUBMIT);
    d->last_submission = wgpuQueueSubmitForIndex(d->queue, 1, &buffer);
    d->submitted = true;
    d->pending_writes = false;
    wgpuCommandBufferRelease(buffer);
    wgpuCommandEncoderRelease(encoder);
    /* The times of a span come back when the device has run it: the buffer is mapped then. */
    if (d->span_pending >= 0) {
        SpanSlot &slot = d->span_slots[d->span_pending];
        d->span_pending = -1;
        slot.state.store(1);
        WGPUBufferMapCallbackInfo callback = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
        callback.mode = WGPUCallbackMode_AllowSpontaneous;
        callback.callback = on_span_map;
        callback.userdata1 = &slot;
        wgpuBufferMapAsync(slot.buffer, WGPUMapMode_Read, 0, 16, callback);
    }
    if (d->timing_pending >= 0) {
        TimingSlot &slot = d->timing_slots[d->timing_pending];
        d->timing_pending = -1;
        WGPUBufferMapCallbackInfo callback = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
        callback.mode = WGPUCallbackMode_AllowSpontaneous;
        callback.callback = on_timing_map;
        callback.userdata1 = &slot;
        wgpuBufferMapAsync(slot.buffer, WGPUMapMode_Read, 0, slot.queries * 8ull, callback);
    }
    /* The reads come back the same way. */
    for (int index : d->readback_encoded) {
        ReadbackSlot &slot = d->readback_slots[index];
        slot.state.store(1);
        WGPUBufferMapCallbackInfo callback = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
        callback.mode = WGPUCallbackMode_AllowSpontaneous;
        callback.callback = on_readback_map;
        callback.userdata1 = &slot;
        wgpuBufferMapAsync(slot.buffer, WGPUMapMode_Read, 0, slot.size, callback);
    }
    d->readback_encoded.clear();
}

/* Takes the results of the spans that have come back. */
void collect_spans(ZrGpuDevice *d) {
    for (SpanSlot &slot : d->span_slots) {
        int state = slot.state.load();
        if (state == 2) {
            const uint64_t *ticks = static_cast<const uint64_t *>(wgpuBufferGetConstMappedRange(slot.buffer, 0, 16));
            if (ticks && ticks[1] >= ticks[0])
                d->span_ns = static_cast<uint64_t>(static_cast<double>(ticks[1] - ticks[0]) *
                                                   static_cast<double>(wgpuQueueGetTimestampPeriod(d->queue)));
            wgpuBufferUnmap(slot.buffer);
            slot.state.store(0);
        } else if (state == 3) {
            slot.state.store(0);
        }
    }
}

/* Gives a pass of a kind (ZR_GPU_TIMED_) the queries of its start and end, while the frame has
 * queries left: the writes to put in its descriptor, or null. */
const WGPUPassTimestampWrites *time_pass(ZrGpuDevice *d, int kind, WGPUPassTimestampWrites &writes) {
    if (!d->timing_this_frame || !d->timing_set || d->timing_queries + 2 > kTimingQueries)
        return nullptr;
    writes = WGPU_PASS_TIMESTAMP_WRITES_INIT;
    writes.querySet = d->timing_set;
    writes.beginningOfPassWriteIndex = d->timing_queries;
    writes.endOfPassWriteIndex = d->timing_queries + 1;
    d->timing_kinds.push_back(static_cast<uint8_t>(kind));
    d->timing_queries += 2;
    return &writes;
}

/* Resolves the queries that an encoder's passes wrote. The next encode's start at the next
 * aligned query. */
void timing_resolve(ZrGpuDevice *d, WGPUCommandEncoder encoder) {
    if (d->timing_queries == d->timing_resolved)
        return;
    wgpuCommandEncoderResolveQuerySet(encoder, d->timing_set, d->timing_resolved, d->timing_queries - d->timing_resolved,
                                      d->timing_resolve, d->timing_resolved * 8ull);
    const uint32_t next = std::min(kTimingQueries, (d->timing_queries + kTimingAlign - 1) / kTimingAlign * kTimingAlign);
    d->timing_kinds.resize(next / 2, kUntimed);
    d->timing_queries = d->timing_resolved = next;
}

/* Ends the timing of a frame: its times go to a free slot, mapped after the encoder's submission.
 * A frame that finds no free slot is not measured. */
void timing_frame_end(ZrGpuDevice *d, WGPUCommandEncoder encoder) {
    timing_resolve(d, encoder);
    d->timing_decided = false;
    d->timing_this_frame = false;
    if (d->timing_queries == 0)
        return;
    for (int k = 0; k < kTimingSlots; k++) {
        const int candidate = (d->timing_next + k) % kTimingSlots;
        TimingSlot &slot = d->timing_slots[candidate];
        if (slot.state.load() != 0)
            continue;
        wgpuCommandEncoderCopyBufferToBuffer(encoder, d->timing_resolve, 0, slot.buffer, 0, d->timing_queries * 8ull);
        slot.state.store(1);
        slot.kinds.swap(d->timing_kinds);
        slot.queries = d->timing_queries;
        d->timing_pending = candidate;
        d->timing_next = (candidate + 1) % kTimingSlots;
        break;
    }
    d->timing_kinds.clear();
    d->timing_queries = d->timing_resolved = 0;
}

/* Adds the times of the frames that have come back to the sums. */
void collect_timing(ZrGpuDevice *d) {
    const double period = static_cast<double>(wgpuQueueGetTimestampPeriod(d->queue));
    for (TimingSlot &slot : d->timing_slots) {
        const int state = slot.state.load();
        if (state == 3) {
            slot.state.store(0);
            continue;
        }
        if (state != 2)
            continue;
        const uint64_t *ticks =
            static_cast<const uint64_t *>(wgpuBufferGetConstMappedRange(slot.buffer, 0, slot.queries * 8ull));
        uint64_t first = UINT64_MAX, last = 0, longest = 0, passes = 0, work = 0;
        for (size_t p = 0; ticks && p < slot.kinds.size() && 2 * p + 1 < slot.queries; p++) {
            const uint8_t kind = slot.kinds[p];
            const uint64_t begin = ticks[2 * p], end = ticks[2 * p + 1];
            if (kind >= ZR_GPU_TIMED_KINDS || end < begin)
                continue;
            const uint64_t ns = static_cast<uint64_t>(static_cast<double>(end - begin) * period);
            d->timed_ns[kind] += ns;
            longest = std::max(longest, ns);
            work += ns;
            first = std::min(first, begin);
            last = std::max(last, end);
            passes++;
        }
        if (passes > 0) {
            d->timed_frames++;
            d->timed_passes += passes;
            d->timed_longest_ns += longest;
            d->timed_span_ns += static_cast<uint64_t>(static_cast<double>(last - first) * period);
            zp_perf_hint_graphics(work + d->span_ns); /* not the span, in which the frame limiter waits */
        }
        wgpuBufferUnmap(slot.buffer);
        slot.state.store(0);
    }
}

/* Writes bytes into a stream's buffer at an offset, leaving out the blocks that the buffer
 * already holds unchanged. The queue's writes and submissions keep their order, so a block left
 * out still holds, for every later draw, what the earlier write put there. A static scene then
 * sends nothing over the bus for its unchanged geometry. */
void write_changed(ZrGpuDevice *d, Stream &s, uint64_t offset, const uint8_t *data, uint64_t bytes) {
    const uint64_t kBlock = 16 * 1024;
    const uint64_t known = s.shadow.size(); /* bytes of the buffer whose content is known */
    if (offset > known) {
        /* Leaving an unshadowed gap [known, offset) out of shadow so we never assume it is zero. */
        write_buffer(d->queue, s.buffer, offset, data, bytes);
        return;
    }
    if (offset + bytes > known)
        s.shadow.resize(offset + bytes);
    uint8_t *shadow = s.shadow.data();
    uint64_t dirty_from = UINT64_MAX; /* the start of the run of changed blocks, if one is open */
    for (uint64_t at = 0; at < bytes; at += kBlock) {
        const uint64_t n = std::min(kBlock, bytes - at);
        const bool same = offset + at + n <= known && std::memcmp(shadow + offset + at, data + at, n) == 0;
        if (same) {
            d->stats.upload_skipped_bytes += n;
            if (dirty_from != UINT64_MAX) {
                write_buffer(d->queue, s.buffer, offset + dirty_from, data + dirty_from, at - dirty_from);
                dirty_from = UINT64_MAX;
            }
            continue;
        }
        std::memcpy(shadow + offset + at, data + at, n);
        if (dirty_from == UINT64_MAX)
            dirty_from = at;
    }
    if (dirty_from != UINT64_MAX)
        write_buffer(d->queue, s.buffer, offset + dirty_from, data + dirty_from, bytes - dirty_from);
}

/* Writes bytes at the end of a stream and returns their offset. A buffer that is too small is
 * replaced by a larger one that first receives what the stream holds, since recorded draws
 * still name it. */
uint64_t stream_write(ZrGpuDevice *d, Stream &s, WGPUBufferUsage usage, const void *data, uint64_t bytes,
                      uint64_t at = UINT64_MAX) {
    /* at: a place at or after the stream's end to write at, leaving what lies between as it is. */
    const uint64_t offset = at != UINT64_MAX && at > s.used ? at : s.used;
    const uint64_t needed = offset + bytes;
    if (needed > s.capacity) {
        uint64_t size = std::max<uint64_t>(s.capacity, 256 * 1024);
        while (size < needed)
            size *= 2;
        WGPUBuffer grown = make_buffer(d, size, usage | WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc);
        if (s.buffer) {
            if (s.used > 0) {
                WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
                wgpuCommandEncoderCopyBufferToBuffer(encoder, s.buffer, 0, grown, 0, s.used);
                submit(d, encoder);
            }
            /* Submitted work may still read the old buffer: the library frees it after that. */
            wgpuBufferRelease(s.buffer);
        }
        s.buffer = grown;
        s.capacity = size;
        /* The new buffer received what the stream holds so far, nothing beyond. */
        if (s.shadow.size() > s.used)
            s.shadow.resize(s.used);
    }
    if (bytes > 0)
        write_changed(d, s, offset, static_cast<const uint8_t *>(data), bytes);
    s.used = needed;
    s.given += bytes;
    return offset;
}

/* A hash of a parameter block, which has no padding. */
uint64_t uniform_hash(const DrawUniform &u) {
    uint64_t words[sizeof(DrawUniform) / 8];
    static_assert(sizeof(DrawUniform) % 8 == 0, "the block is hashed in words");
    std::memcpy(words, &u, sizeof(words));
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (uint64_t w : words) {
        h ^= w;
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 31;
    }
    return h;
}

/* The index of a parameter block among the blocks of this encode, added when it is new. */
uint32_t uniform_of(ZrGpuDevice *d, const DrawUniform &u) {
    if (!d->uniforms.empty() && std::memcmp(&d->uniforms.back(), &u, sizeof(u)) == 0)
        return static_cast<uint32_t>(d->uniforms.size() - 1);
    const uint64_t h = uniform_hash(u);
    auto it = d->uniform_index.find(h);
    if (it != d->uniform_index.end() && std::memcmp(&d->uniforms[it->second], &u, sizeof(u)) == 0)
        return it->second;
    const uint32_t index = static_cast<uint32_t>(d->uniforms.size());
    d->uniforms.push_back(u);
    if (it == d->uniform_index.end())
        d->uniform_index.emplace(h, index);
    return index;
}

void flush_image_uniforms(ZrGpuDevice *d) {
    if (d->image_batch_count == 0 || !d->image_uniforms)
        return;
    const uint32_t first_part = std::min(d->image_batch_count, kImageUniformSlots - d->image_batch_start);
    wgpuQueueWriteBuffer(d->queue, d->image_uniforms, static_cast<uint64_t>(d->image_batch_start) * kUniformStride,
                         d->image_uniform_staging.data(), static_cast<size_t>(first_part) * kUniformStride);
    if (d->image_batch_count > first_part) {
        const uint32_t rest = d->image_batch_count - first_part;
        wgpuQueueWriteBuffer(d->queue, d->image_uniforms, 0,
                             d->image_uniform_staging.data() + static_cast<size_t>(first_part) * kUniformStride,
                             static_cast<size_t>(rest) * kUniformStride);
    }
    d->image_batch_count = 0;
    d->image_uniform_staging.clear();
}

/* The commands from at on that one call can draw: shadow draws in a row with the same image and buffers. */
uint32_t shadow_run(const ZrGpuDevice *d, size_t at) {
    const Cmd &first = d->commands[at];
    size_t end = at + 1;
    while (d->multi_draw && end < d->commands.size()) {
        const Cmd &c = d->commands[end];
        if (c.type != first.type || c.texture != first.texture || (c.texture && c.sampler != first.sampler) ||
            c.vertex_buffer != first.vertex_buffer || c.index_buffer != first.index_buffer)
            break;
        end++;
    }
    return static_cast<uint32_t>(end - at);
}

/* Draws run shadow draws whose arguments start at the number arg. */
void draw_shadow_run(ZrGpuDevice *d, WGPURenderPassEncoder pass, const Cmd &cmd, uint32_t arg, uint32_t run) {
    if (d->multi_draw && run > 1)
        wgpuRenderPassEncoderMultiDrawIndexedIndirect(pass, d->shadow_args_buffer, static_cast<uint64_t>(arg) * 20, run);
    else
        wgpuRenderPassEncoderDrawIndexed(pass, cmd.count, 1, cmd.first, cmd.base_vertex, cmd.uniform);
    d->stats.draws += run;
}

/* Encodes every recorded command. State that a draw would set again unchanged is left as it is. */
void encode_commands(ZrGpuDevice *d, WGPUCommandEncoder encoder) {
    if (!d->timing_decided) {
        const uint32_t every = g_pass_timing_every.load(std::memory_order_relaxed);
        d->timing_this_frame = every > 0 && (d->timing_frame_counter++ % every) == 0;
        d->timing_decided = true;
    }
    flush_image_uniforms(d);
    ZrGpuStats &stats = d->stats;
    stats.vertex_bytes += d->vertex_stream.given + d->surface_stream.given + d->second_stream.given;
    stats.index_bytes += d->index_stream.used;
    if (d->immediates) {
        stats.uniform_blocks += static_cast<uint32_t>(d->uniforms.size());
    } else if (!d->uniforms.empty()) {
        uint64_t bytes = d->uniforms.size() * kUniformStride;
        uint64_t before = d->uniform_capacity;
        grow_buffer(d, &d->uniform_buffer, &d->uniform_capacity, bytes, WGPUBufferUsage_Uniform);
        if (d->uniform_capacity != before || !d->uniform_group) {
            if (d->uniform_group)
                wgpuBindGroupRelease(d->uniform_group);
            WGPUBindGroupEntry entry = WGPU_BIND_GROUP_ENTRY_INIT;
            entry.binding = 0;
            entry.buffer = d->uniform_buffer;
            entry.size = sizeof(DrawUniform);
            WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            group_desc.layout = d->uniform_layout;
            group_desc.entryCount = 1;
            group_desc.entries = &entry;
            d->uniform_group = wgpuDeviceCreateBindGroup(d->device, &group_desc);
        }
        d->uniform_staging.resize(bytes);
        for (size_t i = 0; i < d->uniforms.size(); i++)
            std::memcpy(&d->uniform_staging[i * kUniformStride], &d->uniforms[i], sizeof(DrawUniform));
        write_buffer(d->queue, d->uniform_buffer, 0, d->uniform_staging.data(), bytes);
        stats.uniform_bytes += bytes;
        stats.uniform_blocks += static_cast<uint32_t>(d->uniforms.size());
    }

    /* The lighting records of this encode, in a storage buffer of their own, and the shadow map
     * they read. */
    if (!d->lighting.empty() && d->lighting_layout) {
        const uint64_t bytes = d->lighting.size() * sizeof(ZrGpuLighting);
        const uint64_t before = d->lighting_capacity;
        grow_buffer(d, &d->lighting_buffer, &d->lighting_capacity, bytes, WGPUBufferUsage_Storage);
        ZrGpuShadowMap *map = d->shadow_map ? d->shadow_map : d->shadow_blank;
        if (d->lighting_capacity != before || !d->lighting_group || d->lighting_group_map != map) {
            if (d->lighting_group)
                wgpuBindGroupRelease(d->lighting_group);
            WGPUBindGroupEntry entries[9] = {
                WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
            entries[0].binding = 0;
            entries[0].buffer = d->lighting_buffer;
            entries[0].size = d->lighting_capacity;
            entries[1].binding = 1;
            entries[1].buffer = d->shadow_receive_buffer;
            entries[1].size = sizeof(ZrGpuShadowReceive);
            entries[2].binding = 2;
            entries[2].textureView = map->array_view;
            entries[3].binding = 3;
            entries[3].textureView = map->owner_array_view;
            entries[4].binding = 4;
            entries[4].sampler = d->samplers[ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V];
            entries[5].binding = 5;
            entries[5].textureView = map->spread_array_views[0];
            entries[6].binding = 6;
            entries[6].textureView = map->spread_array_views[1];
            entries[7].binding = 7;
            entries[7].sampler = d->shadow_compare_sampler;
            entries[8].binding = 8;
            entries[8].textureView = map->receiver_array_view;
            WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            group_desc.layout = d->lighting_layout;
            group_desc.entryCount = 9;
            group_desc.entries = entries;
            d->lighting_group = wgpuDeviceCreateBindGroup(d->device, &group_desc);
            d->lighting_group_map = map;
        }
        write_buffer(d->queue, d->lighting_buffer, 0, d->lighting.data(), static_cast<size_t>(bytes));
        ZrGpuShadowReceive receive = {};
        if (d->shadow_map)
            receive = d->shadow_receive;
        receive.size = static_cast<float>(map->size);
        write_buffer(d->queue, d->shadow_receive_buffer, 0, &receive, sizeof(receive));
        stats.uniform_bytes += bytes + sizeof(receive);
    } else if (d->shadow_map && d->shadow_receive_buffer) {
        ZrGpuShadowReceive receive = d->shadow_receive;
        receive.size = static_cast<float>(d->shadow_map->size);
        write_buffer(d->queue, d->shadow_receive_buffer, 0, &receive, sizeof(receive));
        stats.uniform_bytes += sizeof(receive);
    }
    /* The caster data of this encode's shadow passes. */
    if (d->shadow_layout && !d->shadow_data[0].empty()) {
        bool grown = !d->shadow_group;
        for (int k = 0; k < 4; k++) {
            const uint64_t before = d->shadow_capacity[k];
            const uint64_t bytes = std::max<uint64_t>(d->shadow_data[k].size(), 256);
            grow_buffer(d, &d->shadow_buffers[k], &d->shadow_capacity[k], bytes, WGPUBufferUsage_Storage);
            grown = grown || d->shadow_capacity[k] != before;
            if (!d->shadow_data[k].empty()) {
                write_buffer(d->queue, d->shadow_buffers[k], 0, d->shadow_data[k].data(), d->shadow_data[k].size());
                stats.uniform_bytes += d->shadow_data[k].size();
            }
        }
        if (grown) {
            if (d->shadow_group)
                wgpuBindGroupRelease(d->shadow_group);
            WGPUBindGroupEntry entries[4] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                                             WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
            for (uint32_t k = 0; k < 4; k++) {
                entries[k].binding = k;
                entries[k].buffer = d->shadow_buffers[k];
                entries[k].size = d->shadow_capacity[k];
            }
            WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            group_desc.layout = d->shadow_layout;
            group_desc.entryCount = 4;
            group_desc.entries = entries;
            d->shadow_group = wgpuDeviceCreateBindGroup(d->device, &group_desc);
        }
    }

    if (d->multi_draw) {
        d->shadow_args.clear();
        for (const Cmd &c : d->commands) {
            if (c.type != CmdType::ShadowDraw && c.type != CmdType::ShadowReceiverDraw)
                continue;
            const uint32_t args[5] = {c.count, 1, c.first, static_cast<uint32_t>(c.base_vertex), c.uniform};
            d->shadow_args.insert(d->shadow_args.end(), args, args + 5);
        }
        if (!d->shadow_args.empty()) {
            const uint64_t bytes = d->shadow_args.size() * sizeof(uint32_t);
            grow_buffer(d, &d->shadow_args_buffer, &d->shadow_args_capacity, bytes, WGPUBufferUsage_Indirect);
            write_buffer(d->queue, d->shadow_args_buffer, 0, d->shadow_args.data(), static_cast<size_t>(bytes));
            stats.uniform_bytes += bytes;
        }
    }

    /* Post-occlusion ambient occlusion bind group and parameters for translucent draws. */
    d->occlusion_group_active = nullptr;
    if (d->occlusion_layout && d->occluded_recorded) {
        ZrGpuTexture *occ_f = d->occlusion_factor && d->occlusion_distance ? d->occlusion_factor : d->white;
        ZrGpuTexture *occ_d = d->occlusion_factor && d->occlusion_distance ? d->occlusion_distance : d->white;
        for (int i = 0; i < ZrGpuDevice::kOcclusionGroupSlots; i++) {
            if (d->occlusion_groups[i].group && d->occlusion_groups[i].factor == occ_f &&
                d->occlusion_groups[i].distance == occ_d) {
                d->occlusion_group_active = d->occlusion_groups[i].group;
                break;
            }
        }
        if (!d->occlusion_group_active) {
            int slot = -1;
            for (int i = 0; i < ZrGpuDevice::kOcclusionGroupSlots; i++) {
                if (!d->occlusion_groups[i].group) {
                    slot = i;
                    break;
                }
            }
            if (slot < 0) {
                slot = d->occlusion_group_next;
                d->occlusion_group_next = (d->occlusion_group_next + 1) % ZrGpuDevice::kOcclusionGroupSlots;
                wgpuBindGroupRelease(d->occlusion_groups[slot].group);
                d->occlusion_groups[slot] = {};
            }
            WGPUBindGroupEntry entries[3] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                                             WGPU_BIND_GROUP_ENTRY_INIT};
            entries[0].binding = 0;
            entries[0].buffer = d->occlusion_uniform;
            entries[0].size = sizeof(d->occlusion_params);
            entries[1].binding = 1;
            entries[1].textureView = occ_f->view;
            entries[2].binding = 2;
            entries[2].textureView = occ_d->view;
            WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            group_desc.layout = d->occlusion_layout;
            group_desc.entryCount = 3;
            group_desc.entries = entries;
            d->occlusion_groups[slot].group = wgpuDeviceCreateBindGroup(d->device, &group_desc);
            d->occlusion_groups[slot].factor = occ_f;
            d->occlusion_groups[slot].distance = occ_d;
            d->occlusion_group_active = d->occlusion_groups[slot].group;
        }
        const float zero[4] = {};
        const float *params = d->occlusion_factor && d->occlusion_distance ? d->occlusion_params : zero;
        write_buffer(d->queue, d->occlusion_uniform, 0, params, sizeof(d->occlusion_params));
        stats.uniform_bytes += sizeof(d->occlusion_params);
    }

    /* Soft-particle depth bind group and linearisation parameters. */
    d->soft_depth_group_active = nullptr;
    if (d->soft_depth_layout && d->soft_depth_recorded && d->soft_depth && d->soft_depth->depth_view) {
        ZrGpuTexture *sd = d->soft_depth;
        for (int i = 0; i < ZrGpuDevice::kSoftDepthGroupSlots; i++) {
            if (d->soft_depth_groups[i].group && d->soft_depth_groups[i].depth == sd) {
                d->soft_depth_group_active = d->soft_depth_groups[i].group;
                break;
            }
        }
        if (!d->soft_depth_group_active) {
            int slot = -1;
            for (int i = 0; i < ZrGpuDevice::kSoftDepthGroupSlots; i++) {
                if (!d->soft_depth_groups[i].group) {
                    slot = i;
                    break;
                }
            }
            if (slot < 0) {
                slot = d->soft_depth_group_next;
                d->soft_depth_group_next = (d->soft_depth_group_next + 1) % ZrGpuDevice::kSoftDepthGroupSlots;
                wgpuBindGroupRelease(d->soft_depth_groups[slot].group);
                d->soft_depth_groups[slot] = {};
            }
            WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
            entries[0].binding = 0;
            entries[0].buffer = d->soft_depth_uniform;
            entries[0].size = sizeof(d->soft_depth_params);
            entries[1].binding = 1;
            entries[1].textureView = sd->depth_view;
            WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            group_desc.layout = d->soft_depth_layout;
            group_desc.entryCount = 2;
            group_desc.entries = entries;
            d->soft_depth_groups[slot].group = wgpuDeviceCreateBindGroup(d->device, &group_desc);
            d->soft_depth_groups[slot].depth = sd;
            d->soft_depth_group_active = d->soft_depth_groups[slot].group;
        }
        write_buffer(d->queue, d->soft_depth_uniform, 0, d->soft_depth_params, sizeof(d->soft_depth_params));
        stats.uniform_bytes += sizeof(d->soft_depth_params);
    }

    WGPURenderPassEncoder pass = nullptr;
    int pass_width = 0, pass_height = 0;
    /* What the pass has bound. A new pass starts with nothing known. */
    WGPURenderPipeline bound_pipeline = nullptr;
    uint32_t bound_stencil = 0, bound_uniform = 0;
    float bound_constant = 0;
    WGPUBindGroup bound_texture = nullptr;
    WGPUBuffer bound_vertices = nullptr, bound_indices = nullptr, bound_surface = nullptr;
    /* The second-layer vertices bound at slots 1 and 2, with their offsets. */
    WGPUBuffer bound_second[2] = {};
    uint64_t bound_second_offset[2] = {};
    int bound_scissor[4] = {};
    int span_slot = -1; /* the slot of a span begun in this encode */
    bool stencil_known = false, constant_known = false, uniform_known = false, scissor_known = false;
    bool lighting_bound = false;
    bool soft_bound = false;
    bool bound_lit = false; /* the bound pipeline lights each pixel (its layout is the lit one) */
    bool bound_occlude = false;
    bool bound_soft = false;
    bool bound_has_second = false;
    bool bound_depth_only = false;
    int occlusion_bound_slot = -1;
    /* The map whose touched tiles were cleared last, for its layers up to shadow_cleared_layer. */
    const ZrGpuShadowMap *shadow_cleared = nullptr;
    int shadow_cleared_layer = -1;
    int shadow_tile_index = 0, shadow_wide_index = 0;
    ZrGpuShadowMap *active_shadow_map = nullptr;
    int active_shadow_layer = 0;
    size_t shadow_draw_begin = 0;
    uint32_t shadow_arg = 0, shadow_arg_begin = 0; /* the arguments of the next shadow draw, and of the pass's first */
    WGPUComputePassEncoder img_compute = nullptr;
    int img_compute_timing = -1;
    auto end_img_compute = [&]() {
        if (!img_compute)
            return;
        wgpuComputePassEncoderEnd(img_compute);
        wgpuComputePassEncoderRelease(img_compute);
        img_compute = nullptr;
        img_compute_timing = -1;
    };
    for (size_t cmd_idx = 0; cmd_idx < d->commands.size(); cmd_idx++) {
        const Cmd &cmd = d->commands[cmd_idx];
        if (cmd.type != CmdType::ImageCompute)
            end_img_compute();
        switch (cmd.type) {
        case CmdType::PassBegin: {
            WGPURenderPassColorAttachment colors[1 + ZR_GPU_OUTPUT_KINDS];
            size_t color_count = 0;
            if (cmd.color) {
                WGPURenderPassColorAttachment &color = colors[0];
                color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
                color.view = cmd.color->view;
                color.loadOp = cmd.clear.clear_color ? WGPULoadOp_Clear : WGPULoadOp_Load;
                color.storeOp = WGPUStoreOp_Store;
                color.clearValue = {cmd.clear.r, cmd.clear.g, cmd.clear.b, cmd.clear.a};
                /* The extra outputs at 1 + kind, with no attachment where the pass has none. */
                color_count = 1;
                for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++) {
                    if (!cmd.outputs[k])
                        continue;
                    while (color_count < static_cast<size_t>(1 + k)) {
                        colors[color_count] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
                        colors[color_count].view = nullptr;
                        color_count++;
                    }
                    WGPURenderPassColorAttachment &output = colors[color_count++];
                    output = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
                    output.view = cmd.outputs[k]->view;
                    output.loadOp = cmd.clear.clear_outputs ? WGPULoadOp_Clear : WGPULoadOp_Load;
                    output.storeOp = WGPUStoreOp_Store;
                    output.clearValue = {0, 0, 0, 0};
                }
            }
            WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
            if (cmd.depth) {
                depth.view = cmd.depth->view;
                if (cmd.depth_read_only) {
                    depth.depthReadOnly = WGPU_TRUE;
                    depth.stencilReadOnly = WGPU_TRUE;
                } else {
                    depth.depthLoadOp = cmd.clear.clear_depth ? WGPULoadOp_Clear : WGPULoadOp_Load;
                    depth.depthStoreOp = WGPUStoreOp_Store;
                    depth.depthClearValue = static_cast<float>(cmd.clear.z) / 16777216.0f;
                    depth.stencilLoadOp = cmd.clear.clear_mask ? WGPULoadOp_Clear : WGPULoadOp_Load;
                    depth.stencilStoreOp = WGPUStoreOp_Store;
                    depth.stencilClearValue = cmd.clear.mask ? 1 : 0;
                }
            }
            WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rp.colorAttachmentCount = color_count;
            rp.colorAttachments = color_count ? colors : nullptr;
            rp.depthStencilAttachment = cmd.depth ? &depth : nullptr;
            WGPUPassTimestampWrites times;
            rp.timestampWrites = time_pass(d, cmd.depth ? ZR_GPU_TIMED_DEPTH : ZR_GPU_TIMED_FLAT, times);
            pass = wgpuCommandEncoderBeginRenderPass(encoder, &rp);
            stats.passes++;
            const ZrGpuTexture *pass_target = cmd.color ? cmd.color : cmd.depth;
            pass_width = pass_target->width;
            pass_height = pass_target->height;
            bound_pipeline = nullptr;
            bound_texture = nullptr;
            stencil_known = constant_known = uniform_known = scissor_known = false;
            lighting_bound = soft_bound = false;
            bound_lit = bound_occlude = bound_soft = bound_has_second = bound_depth_only = false;
            occlusion_bound_slot = -1;
            if (d->vertex_stream.buffer)
                wgpuRenderPassEncoderSetVertexBuffer(pass, 0, d->vertex_stream.buffer, 0, WGPU_WHOLE_SIZE);
            if (d->index_stream.buffer)
                wgpuRenderPassEncoderSetIndexBuffer(pass, d->index_stream.buffer, WGPUIndexFormat_Uint32, 0,
                                                    WGPU_WHOLE_SIZE);
            bound_vertices = d->vertex_stream.buffer;
            bound_indices = d->index_stream.buffer;
            bound_surface = nullptr;
            bound_second[0] = bound_second[1] = nullptr;
            break;
        }
        case CmdType::Compute: {
            /* Batch consecutive CmdType::Compute dispatches into a single WGPUComputePassEncoder,
             * splitting only around span_set timestamp boundaries when GPU span timing is active. */
            size_t run_end = cmd_idx + 1;
            int run_timing = d->span_set ? cmd.timing : 0;
            if (!(run_timing & 2)) {
                while (run_end < d->commands.size() && d->commands[run_end].type == CmdType::Compute) {
                    const int nt = d->span_set ? d->commands[run_end].timing : 0;
                    if (nt & 1)
                        break;
                    run_end++;
                    if (nt & 2) {
                        run_timing |= 2;
                        break;
                    }
                }
            }
            WGPUComputePassDescriptor pass_desc = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
            WGPUPassTimestampWrites writes = WGPU_PASS_TIMESTAMP_WRITES_INIT;
            const bool timed = d->span_set && run_timing != 0;
            if (timed && (run_timing & 1)) {
                /* A free slot for the result, or none: the span is then not measured. */
                span_slot = -1;
                for (int k = 0; k < kSpanSlots && span_slot < 0; k++) {
                    int candidate = (d->span_next + k) % kSpanSlots;
                    if (d->span_slots[candidate].state.load() == 0)
                        span_slot = candidate;
                }
            }
            if (timed && span_slot >= 0) {
                writes.querySet = d->span_set;
                writes.beginningOfPassWriteIndex = (run_timing & 1) ? 0 : WGPU_QUERY_SET_INDEX_UNDEFINED;
                writes.endOfPassWriteIndex = (run_timing & 2) ? 1 : WGPU_QUERY_SET_INDEX_UNDEFINED;
                pass_desc.timestampWrites = &writes;
            }
            WGPUComputePassEncoder compute = wgpuCommandEncoderBeginComputePass(encoder, &pass_desc);
            WGPUComputePipeline bound_cp = nullptr;
            WGPUBindGroup bound_cg = nullptr;
            for (size_t k = cmd_idx; k < run_end; k++) {
                const Cmd &c = d->commands[k];
                if (c.compute != bound_cp) {
                    wgpuComputePassEncoderSetPipeline(compute, c.compute);
                    bound_cp = c.compute;
                }
                if (c.group != bound_cg) {
                    wgpuComputePassEncoderSetBindGroup(compute, 0, c.group, 0, nullptr);
                    bound_cg = c.group;
                }
                wgpuComputePassEncoderDispatchWorkgroups(compute, c.groups[0], c.groups[1], c.groups[2]);
                wgpuBindGroupRelease(c.group);
                stats.compute_dispatches++;
            }
            wgpuComputePassEncoderEnd(compute);
            wgpuComputePassEncoderRelease(compute);
            if (timed && span_slot >= 0 && (run_timing & 2)) {
                wgpuCommandEncoderResolveQuerySet(encoder, d->span_set, 0, 2, d->span_resolve, 0);
                wgpuCommandEncoderCopyBufferToBuffer(encoder, d->span_resolve, 0, d->span_slots[span_slot].buffer, 0,
                                                     16);
                d->span_pending = span_slot;
                d->span_next = (span_slot + 1) % kSpanSlots;
                span_slot = -1;
            }
            cmd_idx = run_end - 1;
            break;
        }
        case CmdType::Draw: {
            if (cmd.pipeline->pipeline != bound_pipeline) {
                wgpuRenderPassEncoderSetPipeline(pass, cmd.pipeline->pipeline);
                /* Immediate data and higher bind groups do not outlive a change of pipeline layout
                 * (between draw, lit, draw_occlude and lit_occlude layouts), and a change between
                 * single-layer and second-layer pipelines invalidates any reused texture group. */
                const bool second_changed = bound_pipeline && cmd.pipeline->second != bound_has_second;
                const bool layout_changed =
                    bound_pipeline &&
                    (cmd.pipeline->lit != bound_lit || cmd.pipeline->occlude != bound_occlude ||
                     cmd.pipeline->soft_particle != bound_soft || second_changed ||
                     cmd.pipeline->depth_only != bound_depth_only);
                if (layout_changed) {
                    if (d->immediates)
                        uniform_known = false;
                    if (second_changed || cmd.pipeline->depth_only != bound_depth_only)
                        bound_texture = nullptr;
                    lighting_bound = false;
                    soft_bound = false;
                    occlusion_bound_slot = -1;
                }
                bound_pipeline = cmd.pipeline->pipeline;
                bound_lit = cmd.pipeline->lit;
                bound_occlude = cmd.pipeline->occlude;
                bound_soft = cmd.pipeline->soft_particle;
                bound_has_second = cmd.pipeline->second;
                bound_depth_only = cmd.pipeline->depth_only;
                stats.pipeline_sets++;
            }
            /* A pipeline whose mask test is off and that keeps or inverts the bit does not read
             * the reference. bound_stencil stays the value last set in the pass. */
            if (cmd.pipeline->uses_reference && (!stencil_known || bound_stencil != cmd.pipeline->stencil_reference)) {
                wgpuRenderPassEncoderSetStencilReference(pass, cmd.pipeline->stencil_reference);
                bound_stencil = cmd.pipeline->stencil_reference;
                stencil_known = true;
            }
            if (cmd.pipeline->uses_constant && (!constant_known || bound_constant != cmd.blend_constant)) {
                WGPUColor constant = {cmd.blend_constant, cmd.blend_constant, cmd.blend_constant, cmd.blend_constant};
                wgpuRenderPassEncoderSetBlendConstant(pass, &constant);
                bound_constant = cmd.blend_constant;
                constant_known = true;
            }
            if (!uniform_known || bound_uniform != cmd.uniform) {
                if (d->immediates) {
                    wgpuRenderPassEncoderSetImmediates(pass, 0, &d->uniforms[cmd.uniform], sizeof(DrawUniform));
                    stats.uniform_bytes += sizeof(DrawUniform);
                } else {
                    uint32_t offset = cmd.uniform * kUniformStride;
                    wgpuRenderPassEncoderSetBindGroup(pass, 0, d->uniform_group, 1, &offset);
                    stats.bind_group_sets++;
                }
                bound_uniform = cmd.uniform;
                uniform_known = true;
            }
            if (!cmd.pipeline->depth_only) {
                ZrGpuTexture *texture = cmd.texture ? cmd.texture : d->white;
                /* An untextured draw does not use its sample (draw.wgsl, flags.x 0), so it keeps the
                 * group an earlier draw of the pass bound. The first draw of a pass binds white. */
                WGPUBindGroup group =
                    cmd.texture2 ? texture_pair_group(d, texture, cmd.sampler, cmd.texture2, cmd.sampler2)
                    : !cmd.texture && !cmd.pipeline->second && bound_texture ? bound_texture
                                                                             : texture_group(d, texture, cmd.sampler);
                if (group != bound_texture) {
                    wgpuRenderPassEncoderSetBindGroup(pass, d->immediates ? 0 : 1, group, 0, nullptr);
                    bound_texture = group;
                    stats.bind_group_sets++;
                }
            }
            if (cmd.pipeline->lit) {
                if (!d->lighting_group)
                    break; /* no record was given: the draw cannot be lit */
                if (!lighting_bound) {
                    wgpuRenderPassEncoderSetBindGroup(pass, d->immediates ? 1 : 2, d->lighting_group, 0, nullptr);
                    lighting_bound = true;
                    stats.bind_group_sets++;
                }
            }
            if (cmd.pipeline->occlude) {
                if (!d->occlusion_group_active)
                    break;
                const int occ_slot = (d->immediates ? 1 : 2) + (cmd.pipeline->lit ? 1 : 0);
                if (occlusion_bound_slot != occ_slot) {
                    wgpuRenderPassEncoderSetBindGroup(pass, static_cast<uint32_t>(occ_slot), d->occlusion_group_active,
                                                     0, nullptr);
                    occlusion_bound_slot = occ_slot;
                    stats.bind_group_sets++;
                }
            }
            if (cmd.pipeline->soft_particle) {
                if (!d->soft_depth_group_active)
                    break;
                if (!soft_bound) {
                    wgpuRenderPassEncoderSetBindGroup(pass, d->immediates ? 1 : 2, d->soft_depth_group_active, 0,
                                                      nullptr);
                    soft_bound = true;
                    stats.bind_group_sets++;
                }
            }
            int sx = 0, sy = 0, sw = pass_width, sh = pass_height;
            if (cmd.scissor) {
                sx = std::clamp(cmd.sx, 0, pass_width);
                sy = std::clamp(cmd.sy, 0, pass_height);
                sw = std::clamp(cmd.sx + cmd.sw, sx, pass_width) - sx;
                sh = std::clamp(cmd.sy + cmd.sh, sy, pass_height) - sy;
            }
            if (sw <= 0 || sh <= 0)
                break;
            if (!scissor_known || bound_scissor[0] != sx || bound_scissor[1] != sy || bound_scissor[2] != sw ||
                bound_scissor[3] != sh) {
                wgpuRenderPassEncoderSetScissorRect(pass, static_cast<uint32_t>(sx), static_cast<uint32_t>(sy),
                                                    static_cast<uint32_t>(sw), static_cast<uint32_t>(sh));
                bound_scissor[0] = sx;
                bound_scissor[1] = sy;
                bound_scissor[2] = sw;
                bound_scissor[3] = sh;
                scissor_known = true;
                stats.scissor_sets++;
            }
            const WGPUBuffer vertices = cmd.vertex_buffer ? cmd.vertex_buffer : d->vertex_stream.buffer;
            const WGPUBuffer indices = cmd.index_buffer ? cmd.index_buffer : d->index_stream.buffer;
            if (vertices != bound_vertices) {
                wgpuRenderPassEncoderSetVertexBuffer(pass, 0, vertices, 0, WGPU_WHOLE_SIZE);
                bound_vertices = vertices;
            }
            if (cmd.pipeline->reads_surface) {
                const WGPUBuffer surface = cmd.surface_buffer ? cmd.surface_buffer : d->surface_stream.buffer;
                if (surface != bound_surface) {
                    wgpuRenderPassEncoderSetVertexBuffer(pass, 1, surface, 0, WGPU_WHOLE_SIZE);
                    bound_surface = surface;
                }
            }
            if (cmd.pipeline->reads_surface)
                bound_second[0] = nullptr; /* slot 1 holds the surface */
            if (cmd.pipeline->second) {
                /* The second-layer vertices follow the surface's buffer where the pipeline reads one. */
                const uint32_t slot = cmd.pipeline->reads_surface ? 2 : 1;
                const WGPUBuffer second = cmd.second_buffer ? cmd.second_buffer : d->second_stream.buffer;
                if (second != bound_second[slot - 1] || cmd.second_offset != bound_second_offset[slot - 1]) {
                    wgpuRenderPassEncoderSetVertexBuffer(pass, slot, second, cmd.second_offset, WGPU_WHOLE_SIZE);
                    bound_second[slot - 1] = second;
                    bound_second_offset[slot - 1] = cmd.second_offset;
                }
                if (slot == 1)
                    bound_surface = nullptr; /* slot 1 holds the second-layer vertices */
            }
            if (cmd.indexed && indices != bound_indices) {
                wgpuRenderPassEncoderSetIndexBuffer(pass, indices, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
                bound_indices = indices;
            }
            if (cmd.indexed)
                wgpuRenderPassEncoderDrawIndexed(pass, cmd.count, 1, cmd.first, cmd.base_vertex, 0);
            else
                wgpuRenderPassEncoderDraw(pass, cmd.count, 1, cmd.first, 0);
            stats.draws++;
            break;
        }
        case CmdType::ShadowPass: {
            /* The layer's touched tiles start clear. The passes of a map's layers in order clear them all at the
             * first drawn, which keeps a clear from standing between them and leaves none of a layer that is not
             * drawn (zr_shadow::Frame.windowed). */
            const uint64_t layer_bytes =
                static_cast<uint64_t>(cmd.shadow_map->tile_side) * cmd.shadow_map->tile_side * 4;
            if (cmd.slot == 0 || shadow_cleared != cmd.shadow_map || cmd.slot <= shadow_cleared_layer)
                wgpuCommandEncoderClearBuffer(
                    encoder, cmd.shadow_map->touched, 0,
                    cmd.shadow_map->touched_stride * static_cast<uint64_t>(cmd.shadow_map->layers - 1) + layer_bytes);
            shadow_cleared = cmd.shadow_map;
            shadow_cleared_layer = cmd.slot;
            shadow_tile_index = cmd.shadow_map->tile_size == 16 ? 1 : 0;
            shadow_wide_index = cmd.shadow_map->wide_owners ? 1 : 0;
            WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
            depth.view = cmd.shadow_map->layer_views[static_cast<size_t>(cmd.slot)];
            depth.depthLoadOp = WGPULoadOp_Clear;
            depth.depthStoreOp = WGPUStoreOp_Store;
            depth.depthClearValue = 1.0f;
            WGPURenderPassColorAttachment owner = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            owner.view = cmd.shadow_map->owner_layer_views[static_cast<size_t>(cmd.slot)];
            owner.loadOp = WGPULoadOp_Clear;
            owner.storeOp = WGPUStoreOp_Store;
            owner.clearValue = {0, 0, 0, 0};
            WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rp.colorAttachmentCount = 1;
            rp.colorAttachments = &owner;
            rp.depthStencilAttachment = &depth;
            WGPUPassTimestampWrites times;
            rp.timestampWrites = time_pass(d, ZR_GPU_TIMED_SHADOW, times);
            pass = wgpuCommandEncoderBeginRenderPass(encoder, &rp);
            stats.passes++;
            pass_width = pass_height = cmd.shadow_map->size;
            bound_pipeline = nullptr;
            bound_texture = nullptr;
            bound_vertices = bound_indices = bound_surface = nullptr;
            bound_second[0] = bound_second[1] = nullptr;
            stencil_known = constant_known = uniform_known = scissor_known = false;
            lighting_bound = soft_bound = false;
            bound_lit = bound_occlude = bound_soft = bound_has_second = false;
            occlusion_bound_slot = -1;
            if (d->shadow_group)
                wgpuRenderPassEncoderSetBindGroup(pass, 0, d->shadow_group, 0, nullptr);
            wgpuRenderPassEncoderSetBindGroup(pass, 2, cmd.shadow_map->touched_groups[static_cast<size_t>(cmd.slot)], 0,
                                              nullptr);
            active_shadow_map = cmd.shadow_map;
            active_shadow_layer = cmd.slot;
            shadow_draw_begin = cmd_idx + 1;
            shadow_arg_begin = shadow_arg;
            break;
        }
        case CmdType::ShadowDraw: {
            const uint32_t run = shadow_run(d, cmd_idx), arg = shadow_arg;
            shadow_arg += run;
            cmd_idx += run - 1;
            if (!d->shadow_group)
                break;
            WGPURenderPipeline pipeline =
                d->shadow_pipelines[shadow_wide_index][shadow_tile_index][cmd.texture ? 1 : 0];
            if (pipeline != bound_pipeline) {
                wgpuRenderPassEncoderSetPipeline(pass, pipeline);
                bound_pipeline = pipeline;
                stats.pipeline_sets++;
            }
            if (cmd.texture) {
                WGPUBindGroup group = texture_group(d, cmd.texture, cmd.sampler);
                if (group != bound_texture) {
                    wgpuRenderPassEncoderSetBindGroup(pass, 1, group, 0, nullptr);
                    bound_texture = group;
                    stats.bind_group_sets++;
                }
            } else if (!bound_texture) {
                /* The opaque pipeline's layout names the texture group too. */
                bound_texture = texture_group(d, d->white, 0);
                wgpuRenderPassEncoderSetBindGroup(pass, 1, bound_texture, 0, nullptr);
            }
            if (cmd.vertex_buffer != bound_vertices) {
                wgpuRenderPassEncoderSetVertexBuffer(pass, 0, cmd.vertex_buffer, 0, WGPU_WHOLE_SIZE);
                bound_vertices = cmd.vertex_buffer;
            }
            if (cmd.index_buffer != bound_indices) {
                wgpuRenderPassEncoderSetIndexBuffer(pass, cmd.index_buffer, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
                bound_indices = cmd.index_buffer;
            }
            draw_shadow_run(d, pass, cmd, arg, run);
            break;
        }
        case CmdType::ShadowReceiverPass: {
            shadow_tile_index = cmd.shadow_map->tile_size == 16 ? 1 : 0;
            WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
            depth.view = cmd.shadow_map->receiver_layer_views[static_cast<size_t>(cmd.slot)];
            depth.depthLoadOp = WGPULoadOp_Clear;
            depth.depthStoreOp = WGPUStoreOp_Store;
            depth.depthClearValue = 1.0f;
            WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rp.colorAttachmentCount = 0;
            rp.colorAttachments = nullptr;
            rp.depthStencilAttachment = &depth;
            WGPUPassTimestampWrites times;
            rp.timestampWrites = time_pass(d, ZR_GPU_TIMED_SHADOW, times);
            pass = wgpuCommandEncoderBeginRenderPass(encoder, &rp);
            stats.passes++;
            pass_width = pass_height = cmd.shadow_map->size;
            bound_pipeline = nullptr;
            bound_texture = nullptr;
            bound_vertices = bound_indices = bound_surface = nullptr;
            bound_second[0] = bound_second[1] = nullptr;
            stencil_known = constant_known = uniform_known = scissor_known = false;
            lighting_bound = soft_bound = false;
            bound_lit = bound_occlude = bound_soft = bound_has_second = false;
            occlusion_bound_slot = -1;
            if (d->shadow_group)
                wgpuRenderPassEncoderSetBindGroup(pass, 0, d->shadow_group, 0, nullptr);
            if (cmd.shadow_map->receiver_tiles_group)
                wgpuRenderPassEncoderSetBindGroup(pass, 2, cmd.shadow_map->receiver_tiles_group, 0, nullptr);
            if (cmd.scissor)
                wgpuRenderPassEncoderSetScissorRect(pass, static_cast<uint32_t>(cmd.sx), static_cast<uint32_t>(cmd.sy),
                                                    static_cast<uint32_t>(cmd.sw), static_cast<uint32_t>(cmd.sh));
            break;
        }
        case CmdType::ShadowReceiverDraw: {
            const uint32_t run = shadow_run(d, cmd_idx), arg = shadow_arg;
            shadow_arg += run;
            cmd_idx += run - 1;
            if (!d->shadow_group)
                break;
            WGPURenderPipeline pipeline = d->shadow_receiver_pipelines[shadow_tile_index][cmd.texture ? 1 : 0];
            if (pipeline != bound_pipeline) {
                wgpuRenderPassEncoderSetPipeline(pass, pipeline);
                bound_pipeline = pipeline;
                stats.pipeline_sets++;
            }
            if (cmd.texture) {
                WGPUBindGroup group = texture_group(d, cmd.texture, cmd.sampler);
                if (group != bound_texture) {
                    wgpuRenderPassEncoderSetBindGroup(pass, 1, group, 0, nullptr);
                    bound_texture = group;
                    stats.bind_group_sets++;
                }
            } else if (!bound_texture) {
                bound_texture = texture_group(d, d->white, 0);
                wgpuRenderPassEncoderSetBindGroup(pass, 1, bound_texture, 0, nullptr);
            }
            if (cmd.vertex_buffer != bound_vertices) {
                wgpuRenderPassEncoderSetVertexBuffer(pass, 0, cmd.vertex_buffer, 0, WGPU_WHOLE_SIZE);
                bound_vertices = cmd.vertex_buffer;
            }
            if (cmd.index_buffer != bound_indices) {
                wgpuRenderPassEncoderSetIndexBuffer(pass, cmd.index_buffer, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
                bound_indices = cmd.index_buffer;
            }
            draw_shadow_run(d, pass, cmd, arg, run);
            break;
        }
        case CmdType::PassEnd:
            wgpuRenderPassEncoderEnd(pass);
            wgpuRenderPassEncoderRelease(pass);
            pass = nullptr;
            if (active_shadow_map) {
                if ((d->shadow_receiver_layers & (1u << active_shadow_layer)) != 0u) {
                    /* Replay the layer's dynamic casters into caster_max_depth (GREATER depth test) so
                     * shadow_receiver.wgsl peels against the farthest caster surface at each texel. */
                    WGPURenderPassDepthStencilAttachment max_depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
                    max_depth.view = active_shadow_map->caster_max_layer_views[static_cast<size_t>(active_shadow_layer)];
                    max_depth.depthLoadOp = WGPULoadOp_Clear;
                    max_depth.depthStoreOp = WGPUStoreOp_Store;
                    max_depth.depthClearValue = 0.0f;
                    WGPURenderPassDescriptor max_rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
                    max_rp.colorAttachmentCount = 0;
                    max_rp.colorAttachments = nullptr;
                    max_rp.depthStencilAttachment = &max_depth;
                    WGPUPassTimestampWrites max_times;
                    max_rp.timestampWrites = time_pass(d, ZR_GPU_TIMED_SHADOW, max_times);
                    WGPURenderPassEncoder max_pass = wgpuCommandEncoderBeginRenderPass(encoder, &max_rp);
                    stats.passes++;
                    if (d->shadow_group) {
                        wgpuRenderPassEncoderSetBindGroup(max_pass, 0, d->shadow_group, 0, nullptr);
                        WGPURenderPipeline mp_pipe = nullptr;
                        WGPUBindGroup mp_tex = nullptr;
                        WGPUBuffer mp_vb = nullptr, mp_ib = nullptr;
                        uint32_t max_arg = shadow_arg_begin;
                        for (size_t s = shadow_draw_begin; s < cmd_idx; s++) {
                            const Cmd &sc = d->commands[s];
                            if (sc.type != CmdType::ShadowDraw)
                                continue;
                            const uint32_t run = shadow_run(d, s), arg = max_arg;
                            max_arg += run;
                            s += run - 1;
                            WGPURenderPipeline p = d->shadow_max_pipelines[sc.texture ? 1 : 0];
                            if (p != mp_pipe) {
                                wgpuRenderPassEncoderSetPipeline(max_pass, p);
                                mp_pipe = p;
                                stats.pipeline_sets++;
                            }
                            if (sc.texture) {
                                WGPUBindGroup grp = texture_group(d, sc.texture, sc.sampler);
                                if (grp != mp_tex) {
                                    wgpuRenderPassEncoderSetBindGroup(max_pass, 1, grp, 0, nullptr);
                                    mp_tex = grp;
                                    stats.bind_group_sets++;
                                }
                            } else if (!mp_tex) {
                                mp_tex = texture_group(d, d->white, 0);
                                wgpuRenderPassEncoderSetBindGroup(max_pass, 1, mp_tex, 0, nullptr);
                            }
                            if (sc.vertex_buffer != mp_vb) {
                                wgpuRenderPassEncoderSetVertexBuffer(max_pass, 0, sc.vertex_buffer, 0, WGPU_WHOLE_SIZE);
                                mp_vb = sc.vertex_buffer;
                            }
                            if (sc.index_buffer != mp_ib) {
                                wgpuRenderPassEncoderSetIndexBuffer(max_pass, sc.index_buffer, WGPUIndexFormat_Uint32, 0,
                                                                    WGPU_WHOLE_SIZE);
                                mp_ib = sc.index_buffer;
                            }
                            draw_shadow_run(d, max_pass, sc, arg, run);
                        }
                    }
                    wgpuRenderPassEncoderEnd(max_pass);
                    wgpuRenderPassEncoderRelease(max_pass);
                }
                active_shadow_map = nullptr;
            }
            break;
        case CmdType::Copy: {
            WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            from.texture = cmd.color->texture;
            WGPUTexelCopyTextureInfo to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            to.texture = cmd.depth->texture;
            from.origin = {cmd.first, static_cast<uint32_t>(cmd.base_vertex), 0};
            to.origin = from.origin;
            WGPUExtent3D size = {cmd.count, cmd.uniform, 1};
            wgpuCommandEncoderCopyTextureToTexture(encoder, &from, &to, &size);
            break;
        }
        case CmdType::Resolve: {
            WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            color.view = cmd.color->view;
            color.loadOp = WGPULoadOp_Clear;
            color.storeOp = WGPUStoreOp_Store;
            color.clearValue = {0, 0, 0, 1};
            WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rp.colorAttachmentCount = 1;
            rp.colorAttachments = &color;
            WGPUPassTimestampWrites times;
            rp.timestampWrites = time_pass(d, ZR_GPU_TIMED_VIEWS, times);
            WGPURenderPassEncoder resolve = wgpuCommandEncoderBeginRenderPass(encoder, &rp);
            wgpuRenderPassEncoderSetPipeline(resolve, cmd.resolve);
            wgpuRenderPassEncoderSetBindGroup(resolve, 0, cmd.group, 0, nullptr);
            wgpuRenderPassEncoderDraw(resolve, 3, 1, 0, 0);
            wgpuRenderPassEncoderEnd(resolve);
            wgpuRenderPassEncoderRelease(resolve);
            wgpuBindGroupRelease(cmd.group);
            stats.passes++;
            break;
        }
        case CmdType::Image: {
            WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            color.view = cmd.color->view;
            color.loadOp = cmd.clear.clear_color ? WGPULoadOp_Clear : WGPULoadOp_Load;
            color.storeOp = WGPUStoreOp_Store;
            color.clearValue = {0, 0, 0, 0};
            WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
            rp.colorAttachmentCount = 1;
            rp.colorAttachments = &color;
            WGPUPassTimestampWrites times;
            rp.timestampWrites = time_pass(d, cmd.timing, times);
            WGPURenderPassEncoder image = wgpuCommandEncoderBeginRenderPass(encoder, &rp);
            /* Programs drawn one after the other over the same target share a pass on a phone, whose card holds the
             * target near it for the length of a pass. */
            static const bool joins = zr_phone_way("ZOHAR_JOIN_PASSES");
            for (;; cmd_idx++) {
                const Cmd &one = d->commands[cmd_idx];
                wgpuRenderPassEncoderSetPipeline(image, one.resolve);
                const uint32_t image_offset = one.uniform;
                wgpuRenderPassEncoderSetBindGroup(image, 0, one.group, 1, &image_offset);
                wgpuRenderPassEncoderSetScissorRect(image, static_cast<uint32_t>(one.sx), static_cast<uint32_t>(one.sy),
                                                    static_cast<uint32_t>(one.sw), static_cast<uint32_t>(one.sh));
                /* A program that reads the shadow map takes the lighting group of this work's lit draws, and
                 * draws nothing where the work has none. */
                if (one.lit_group && d->lighting_group)
                    wgpuRenderPassEncoderSetBindGroup(image, 1, d->lighting_group, 0, nullptr);
                if (!one.lit_group || d->lighting_group)
                    wgpuRenderPassEncoderDraw(image, 3, 1, 0, 0);
                wgpuBindGroupRelease(one.group);
                if (!joins || cmd_idx + 1 >= d->commands.size())
                    break;
                const Cmd &next = d->commands[cmd_idx + 1];
                if (next.type != CmdType::Image || next.color != one.color || next.clear.clear_color)
                    break;
            }
            wgpuRenderPassEncoderEnd(image);
            wgpuRenderPassEncoderRelease(image);
            stats.passes++;
            break;
        }
        case CmdType::ImageCompute: {
            if (!img_compute || (d->timing_this_frame && img_compute_timing != cmd.timing)) {
                end_img_compute();
                WGPUComputePassDescriptor cp = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
                WGPUPassTimestampWrites times;
                cp.timestampWrites = time_pass(d, cmd.timing, times);
                img_compute = wgpuCommandEncoderBeginComputePass(encoder, &cp);
                img_compute_timing = cmd.timing;
                stats.passes++;
            }
            wgpuComputePassEncoderSetPipeline(img_compute, cmd.compute);
            const uint32_t offset = cmd.uniform;
            wgpuComputePassEncoderSetBindGroup(img_compute, 0, cmd.group, 1, &offset);
            wgpuComputePassEncoderDispatchWorkgroups(img_compute, cmd.groups[0], cmd.groups[1], cmd.groups[2]);
            wgpuBindGroupRelease(cmd.group);
            stats.compute_dispatches++;
            break;
        }
        case CmdType::ShadowTiles: {
            const uint32_t layers = static_cast<uint32_t>(cmd.slot);
            const uint32_t wg = static_cast<uint32_t>((cmd.shadow_map->tile_side + 7) / 8);
            WGPUComputePassDescriptor cp = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
            WGPUPassTimestampWrites times;
            cp.timestampWrites = time_pass(d, ZR_GPU_TIMED_SHADOW, times);
            WGPUComputePassEncoder tiles = wgpuCommandEncoderBeginComputePass(encoder, &cp);
            wgpuComputePassEncoderSetPipeline(tiles, d->shadow_tiles_pipelines[0]);
            wgpuComputePassEncoderSetBindGroup(tiles, 0, cmd.shadow_map->tile_group, 0, nullptr);
            wgpuComputePassEncoderDispatchWorkgroups(tiles, wg, wg, layers);
            wgpuComputePassEncoderSetPipeline(tiles, d->shadow_tiles_pipelines[1]);
            wgpuComputePassEncoderSetBindGroup(tiles, 0, cmd.shadow_map->spread_group, 0, nullptr);
            wgpuComputePassEncoderDispatchWorkgroups(tiles, wg, wg, layers);
            wgpuComputePassEncoderEnd(tiles);
            wgpuComputePassEncoderRelease(tiles);
            stats.passes++;
            stats.compute_dispatches += 2;
            break;
        }
        case CmdType::Readback: {
            ReadbackSlot &slot = d->readback_slots[cmd.slot];
            wgpuCommandEncoderCopyBufferToBuffer(encoder, cmd.from, cmd.from_offset, slot.buffer, 0, cmd.size);
            slot.state.store(5);
            d->readback_encoded.push_back(cmd.slot);
            break;
        }
        }
    }
    end_img_compute();
    timing_resolve(d, encoder);
    d->commands.clear();
    for (Stream *s : {&d->vertex_stream, &d->index_stream, &d->surface_stream, &d->second_stream}) {
        if (s->used > s->peak_used)
            s->peak_used = s->used;
        if (++s->shrink_frames >= 240) {
            const uint64_t cap = s->shadow.capacity();
            if (cap > (2ull << 20) && cap > s->peak_used * 4) {
                std::vector<uint8_t> trimmed;
                if (s->peak_used > 0)
                    trimmed.reserve(s->peak_used * 2);
                s->shadow.swap(trimmed);
            }
            s->peak_used = 0;
            s->shrink_frames = 0;
        }
        s->used = s->given = 0;
    }
    d->uniforms.clear();
    d->uniform_index.clear();
    d->lighting.clear();
    d->occluded_recorded = false;
    d->soft_depth_recorded = false;
    d->shadow_receiver_layers = 0;
    for (std::vector<uint8_t> &data : d->shadow_data)
        data.clear();
}

/* Frames the device may work on while the next ones are recorded. */
const size_t kFramesInFlight = 2;

/* A device whose frames take longer than this is far behind the program (catch_up). */
const uint64_t kBehindNs = 150000000ull;

#if defined(__ANDROID__)
/* Before a picture of the window is asked for. The graphics library gives the picture one second to be free and takes a
 * longer wait for a lost device, which ends the program (wgpu-hal's acquire maps the timeout of its fence to an unexpected
 * error). The picture is free once the frames before it are drawn: a device that is far behind finishes them first, where
 * the wait has no such end. A device that keeps up never waits here. */
void catch_up(ZrGpuDevice *d) {
    const uint64_t start = zp_time_ns();
    if (!d->behind && (d->frames_in_flight_ns.empty() || start - d->frames_in_flight_ns.front() < kBehindNs))
        return;
    PhaseTimer timer(ZR_GPU_PHASE_WAIT);
    wgpuDevicePoll(d->device, true, nullptr);
    d->behind = zp_time_ns() - start > kBehindNs;
}
#endif

/* Ends a frame: waits until the device has finished the frame kFramesInFlight frames back.
 * Without the wait, a caller that never reads back (a hidden run) could queue work faster than
 * the device runs it, and the queued uploads would grow without bound. */
void end_frame(ZrGpuDevice *d) {
    if (!d->submitted)
        return;
    d->submitted = false;
    d->frames_in_flight.push_back(d->last_submission);
    d->frames_in_flight_ns.push_back(zp_time_ns());
    while (d->frames_in_flight_ns.size() > d->frames_in_flight.size())
        d->frames_in_flight_ns.pop_front(); /* the frames were waited for elsewhere */
    while (d->frames_in_flight.size() > kFramesInFlight) {
        WGPUSubmissionIndex index = d->frames_in_flight.front();
        d->frames_in_flight.pop_front();
        d->frames_in_flight_ns.pop_front();
        PhaseTimer timer(ZR_GPU_PHASE_WAIT);
        const uint64_t start = zp_time_ns();
        wgpuDevicePoll(d->device, true, &index);
        d->behind = d->behind || zp_time_ns() - start > kBehindNs;
        if (d->has_pending_upload && index >= d->pending_upload_submission)
            d->has_pending_upload = false;
    }
}

/* Hands the counters gathered since the last time to the inspector. */
void publish_stats(ZrGpuDevice *d) {
    d->stats.textures = d->live_textures;
    d->stats.texture_bytes = d->live_texture_bytes;
    d->stats.buffer_bytes = d->vertex_stream.capacity + d->index_stream.capacity + d->surface_stream.capacity +
                            d->second_stream.capacity + d->uniform_capacity + d->ui_vertex_capacity + d->ui_index_capacity;
    d->stats.upload_rate_mib_s = d->upload_rate_mib_s;
    collect_spans(d);
    d->stats.compute_ns = d->span_ns;
    collect_timing(d);
    d->stats.timed_frames = d->timed_frames;
    d->stats.timed_passes = d->timed_passes;
    std::memcpy(d->stats.timed_ns, d->timed_ns, sizeof(d->timed_ns));
    d->stats.timed_longest_ns = d->timed_longest_ns;
    d->stats.timed_span_ns = d->timed_span_ns;
    {
        std::lock_guard<std::mutex> lock(last_stats.mutex);
        last_stats.stats = d->stats;
    }
    d->stats = ZrGpuStats{};
}

void end_open_pass(ZrGpuDevice *d) {
    if (d->in_pass)
        zr_gpu_pass_end(d);
}

/* Runs the recorded work, at the end of a frame (frame_end) or within one. */
void flush_work(ZrGpuDevice *d, bool frame_end = false) {
    end_open_pass(d);
    if (d->commands.empty()) {
        if (!frame_end || !d->pending_writes)
            return;
        /* Drain pending queue writes (texture/buffer uploads) when a frame had no draw commands
         * (e.g. skipped frames), so wgpu-native executes them and end_frame() can reclaim staging. */
        WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
        submit(d, encoder);
        return;
    }
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
    encode_commands(d, encoder);
    if (frame_end)
        timing_frame_end(d, encoder);
    submit(d, encoder);
}

/* Below this rate an upload is taken as written into mapped video memory instead of host
 * memory. On the machine where the slow mode was found, uploads into host memory ran at 6 to
 * 10 GiB/s and uploads into the mappable video memory heap at 14 MiB/s. */
const uint32_t kSlowUploadMibPerSecond = ZR_GPU_SLOW_UPLOAD_MIB_S;

/* Times one queue write of a few megabytes, the path that the vertex, index and parameter
 * streams and the texture writes take, and returns its rate. A small write first places the
 * library's upload block, so that the timed write measures the copy. The writes reach the
 * device with the next submission and are never drawn. */
uint32_t measure_upload_rate(ZrGpuDevice *d) {
    const uint64_t bytes = 4 * 1024 * 1024;
    std::vector<uint8_t> data(bytes, 0);
    WGPUBuffer probe = make_buffer(d, bytes, WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
    wgpuQueueWriteBuffer(d->queue, probe, 0, data.data(), 64 * 1024);
    const auto start = std::chrono::steady_clock::now();
    wgpuQueueWriteBuffer(d->queue, probe, 0, data.data(), bytes);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    wgpuBufferRelease(probe);
    const double rate = static_cast<double>(bytes) / (1024.0 * 1024.0) / std::max(seconds, 1e-9);
    return static_cast<uint32_t>(std::min(rate, 4.0e9));
}

/* The compute side of the limits the device is created with. */
void read_compute_caps(const WGPULimits &l, bool timestamps, ZrGpuComputeCaps &out) {
    auto u32 = [](uint32_t v) { return v == WGPU_LIMIT_U32_UNDEFINED ? 0u : v; };
    auto u64 = [](uint64_t v) { return v == WGPU_LIMIT_U64_UNDEFINED ? 0ull : static_cast<unsigned long long>(v); };
    out.max_storage_buffers = u32(l.maxStorageBuffersPerShaderStage);
    out.max_storage_binding_bytes = u64(l.maxStorageBufferBindingSize);
    out.max_buffer_bytes = u64(l.maxBufferSize);
    out.max_uniform_binding_bytes = u64(l.maxUniformBufferBindingSize);
    out.storage_offset_alignment = u32(l.minStorageBufferOffsetAlignment);
    out.max_bind_groups = u32(l.maxBindGroups);
    out.max_bindings_per_group = u32(l.maxBindingsPerBindGroup);
    out.max_workgroup_size_x = u32(l.maxComputeWorkgroupSizeX);
    out.max_workgroup_invocations = u32(l.maxComputeInvocationsPerWorkgroup);
    /* An adapter may offer as many workgroups along an axis as the type holds (Mali: 4294967295), which is
     * also the value that stands for "not said" in the limits a device is asked for: the device then gets
     * the interface's default, 65535. An adapter without compute says 0. */
    out.max_workgroups_per_dimension =
        l.maxComputeWorkgroupsPerDimension == WGPU_LIMIT_U32_UNDEFINED ? 65535u : l.maxComputeWorkgroupsPerDimension;
    out.max_workgroup_storage_bytes = u32(l.maxComputeWorkgroupStorageSize);
    out.timestamps = timestamps;
}

void on_scope(WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView, void *user, void *) {
    *static_cast<int *>(user) = status == WGPUPopErrorScopeStatus_Success && type == WGPUErrorType_NoError ? 1 : -1;
}

/* Builds a compute pipeline of one line. The limits can claim compute shaders that the library
 * then fails to build for the device, so the claim is tried once. The errors stay inside an error
 * scope and do not count as errors of the device. */
bool probe_compute(ZrGpuDevice *d) {
    static const char kProbe[] = "@group(0) @binding(0) var<storage, read_write> word: array<u32>;\n"
                                 "@compute @workgroup_size(1) fn probe() { word[0] = 1u; }\n";
    wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    WGPUShaderModule module = make_shader(d, kProbe, "probe");
    WGPUComputePipelineDescriptor desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    desc.compute.module = module;
    desc.compute.entryPoint = sv("probe");
    WGPUComputePipeline pipeline = module ? wgpuDeviceCreateComputePipeline(d->device, &desc) : nullptr;
    WGPUBindGroupLayout layout = pipeline ? wgpuComputePipelineGetBindGroupLayout(pipeline, 0) : nullptr;
    int result = 0;
    WGPUPopErrorScopeCallbackInfo callback = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
    callback.mode = WGPUCallbackMode_AllowSpontaneous;
    callback.callback = on_scope;
    callback.userdata1 = &result;
    wgpuDevicePopErrorScope(d->device, callback);
    for (int tries = 0; result == 0 && tries < 1000; tries++)
        wgpuDevicePoll(d->device, true, nullptr);
    if (layout)
        wgpuBindGroupLayoutRelease(layout);
    if (pipeline)
        wgpuComputePipelineRelease(pipeline);
    if (module)
        wgpuShaderModuleRelease(module);
    return result == 1 && pipeline && layout;
}

} // namespace

namespace {

/* The reason of the last failed zr_gpu_create, and the line in the log that says it. */
ZrGpuFailure g_failure;

void note_failure(int reason, const char *adapter, const char *backend, const char *feature) {
    g_failure = {};
    g_failure.reason = reason;
    std::snprintf(g_failure.adapter, sizeof(g_failure.adapter), "%s", adapter ? adapter : "");
    std::snprintf(g_failure.backend, sizeof(g_failure.backend), "%s", backend ? backend : "");
    std::snprintf(g_failure.feature, sizeof(g_failure.feature), "%s", feature ? feature : "");
    switch (reason) {
    case ZR_GPU_FAIL_LIBRARY: zlog_write(log_channel(), ZLOG_ERROR, "the graphics library did not start"); break;
    case ZR_GPU_FAIL_SURFACE: zlog_write(log_channel(), ZLOG_ERROR, "the window surface could not be created"); break;
    case ZR_GPU_FAIL_NO_ADAPTER:
        zlog_write(log_channel(), ZLOG_ERROR,
                   "no graphics adapter with Vulkan, Direct3D 12 or Metal was found: the renderer cannot run on this "
                   "machine");
        break;
    case ZR_GPU_FAIL_FEATURE:
        zlog_write(log_channel(), ZLOG_ERROR,
                   "the graphics adapter '%s' (%s) lacks a feature the renderer requires: %s", g_failure.adapter,
                   g_failure.backend, g_failure.feature);
        break;
    case ZR_GPU_FAIL_DEVICE:
        zlog_write(log_channel(), ZLOG_ERROR, "the graphics adapter '%s' (%s) did not make a device", g_failure.adapter,
                   g_failure.backend);
        break;
    case ZR_GPU_FAIL_SHADER_COMPILER:
        zlog_write(log_channel(), ZLOG_ERROR, "Direct3D 12 needs %s beside the program", g_failure.feature);
        break;
    default: break;
    }
}

/* The feature the renderer requires that the adapter's limits do not offer, or null. */
const char *missing_required_feature(const WGPULimits &l) {
    ZrGpuComputeCaps caps = {};
    read_compute_caps(l, false, caps);
    if (caps.max_storage_buffers < ZR_GPU_MIN_STORAGE_BUFFERS)
        return "compute shaders with at least 8 storage buffers per shader stage";
    if (caps.max_workgroup_invocations < ZR_GPU_MIN_WORKGROUP_INVOCATIONS ||
        caps.max_workgroup_size_x < ZR_GPU_MIN_WORKGROUP_INVOCATIONS)
        return "compute workgroups of at least 64 invocations";
    if (caps.max_workgroups_per_dimension == 0 || caps.max_storage_binding_bytes == 0)
        return "compute dispatches over storage buffers";
    return nullptr;
}

#if defined(__linux__) && !defined(__ANDROID__)
/* The Vulkan loader opens every driver it finds, to ask each one for its adapters, and a driver it
 * closes again can leave its libraries in memory (Mesa's drivers of other cards and its software
 * driver bring a compiler library of about 24 MiB). The first attempt lets the loader open only the
 * drivers of the vendors of the machine's display cards, through VK_LOADER_DRIVERS_SELECT. Nothing is
 * limited when the user set a driver choice of the loader, or when a card's vendor is not one of
 * those named here. Returns true when the limit was set. */
bool limit_vulkan_drivers() {
    for (const char *name :
         {"VK_LOADER_DRIVERS_SELECT", "VK_LOADER_DRIVERS_DISABLE", "VK_DRIVER_FILES", "VK_ICD_FILENAMES"})
        if (std::getenv(name))
            return false;
    DIR *dir = opendir("/sys/class/drm");
    if (!dir)
        return false;
    bool nvidia_prop = false, nvidia_nouveau = false, amd = false, intel = false, unknown = false, any = false;
    while (const dirent *entry = readdir(dir)) {
        /* card0, card1...; the outputs of a card (card1-DP-1) and the render nodes are skipped. */
        if (std::strncmp(entry->d_name, "card", 4) != 0 || std::strchr(entry->d_name, '-'))
            continue;
        char path[300];
        std::snprintf(path, sizeof(path), "/sys/class/drm/%s/device/vendor", entry->d_name);
        FILE *f = std::fopen(path, "r");
        unsigned int vendor = 0;
        if (!f || std::fscanf(f, "%x", &vendor) != 1)
            unknown = true;
        if (f)
            std::fclose(f);
        any = true;
        if (vendor == 0x10de) {
            char driver_path[300], link[300];
            std::snprintf(driver_path, sizeof(driver_path), "/sys/class/drm/%s/device/driver", entry->d_name);
            const ssize_t n = readlink(driver_path, link, sizeof(link) - 1);
            if (n > 0) {
                link[n] = '\0';
                const char *slash = std::strrchr(link, '/');
                const char *drv = slash ? slash + 1 : link;
                if (std::strcmp(drv, "nvidia") == 0)
                    nvidia_prop = true;
                else if (std::strcmp(drv, "nouveau") == 0)
                    nvidia_nouveau = true;
                else
                    nvidia_prop = nvidia_nouveau = true;
            } else {
                nvidia_prop = nvidia_nouveau = true;
            }
        } else if (vendor == 0x1002)
            amd = true;
        else if (vendor == 0x8086)
            intel = true;
        else
            unknown = true;
    }
    closedir(dir);
    if (!any || unknown)
        return false;
    std::string select;
    if (nvidia_prop)
        select += "*nvidia*,";
    if (nvidia_nouveau)
        select += "*nouveau*,";
    if (amd)
        select += "*radeon*,*amd*,";
    if (intel)
        select += "*intel*,";
    select.pop_back();
    setenv("VK_LOADER_DRIVERS_SELECT", select.c_str(), 1);
    zlog_write(log_channel(), ZLOG_INFO, "Vulkan drivers first limited to %s", select.c_str());
    return true;
}
#endif

/* The surface of a window, or null. */
WGPUSurface make_surface(WGPUInstance instance, const ZpNativeHandle *native_window) {
    WGPUSurfaceDescriptor surface_desc = WGPU_SURFACE_DESCRIPTOR_INIT;
    WGPUSurfaceSourceWaylandSurface wayland = WGPU_SURFACE_SOURCE_WAYLAND_SURFACE_INIT;
    WGPUSurfaceSourceXlibWindow xlib = WGPU_SURFACE_SOURCE_XLIB_WINDOW_INIT;
    WGPUSurfaceSourceWindowsHWND win32 = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
    WGPUSurfaceSourceMetalLayer metal = WGPU_SURFACE_SOURCE_METAL_LAYER_INIT;
    WGPUSurfaceSourceAndroidNativeWindow android = WGPU_SURFACE_SOURCE_ANDROID_NATIVE_WINDOW_INIT;
    switch (native_window->kind) {
    case ZP_NATIVE_WAYLAND:
        wayland.display = native_window->a;
        wayland.surface = reinterpret_cast<void *>(native_window->b);
        surface_desc.nextInChain = &wayland.chain;
        break;
    case ZP_NATIVE_X11:
        xlib.display = native_window->a;
        xlib.window = native_window->b;
        surface_desc.nextInChain = &xlib.chain;
        break;
    case ZP_NATIVE_WIN32:
        win32.hwnd = native_window->a;
        win32.hinstance = reinterpret_cast<void *>(native_window->b);
        surface_desc.nextInChain = &win32.chain;
        break;
    case ZP_NATIVE_METAL:
        metal.layer = native_window->a;
        surface_desc.nextInChain = &metal.chain;
        break;
    case ZP_NATIVE_ANDROID:
        android.window = native_window->a;
        surface_desc.nextInChain = &android.chain;
        break;
    default: break;
    }
    return wgpuInstanceCreateSurface(instance, &surface_desc);
}

/* Makes the instance, the window's surface and the adapter. On failure releases what it made and
 * returns the ZR_GPU_FAIL_ reason; quiet keeps the adapter request from logging its refusal. */
int open_adapter(ZrGpuDevice *d, const ZpNativeHandle *native_window, WGPUInstanceExtras &extras, bool quiet) {
    WGPUInstanceDescriptor instance_desc = WGPU_INSTANCE_DESCRIPTOR_INIT;
    instance_desc.nextInChain = &extras.chain;
    d->instance = wgpuCreateInstance(&instance_desc);
    if (!d->instance)
        return ZR_GPU_FAIL_LIBRARY;
    int reason = ZR_GPU_FAIL_NONE;

    /* The library aborts the program when it makes a surface and no adapter exists at all: without
     * one the renderer cannot run, and that is said before. */
    WGPUInstanceEnumerateAdapterOptions enumerate = {};
    enumerate.backends = extras.backends;
    if (wgpuInstanceEnumerateAdapters(d->instance, &enumerate, nullptr) == 0)
        reason = ZR_GPU_FAIL_NO_ADAPTER;

    if (!reason && native_window && native_window->kind != ZP_NATIVE_NONE) {
        d->surface = make_surface(d->instance, native_window);
        if (!d->surface)
            reason = ZR_GPU_FAIL_SURFACE;
    }

    if (!reason) {
        WGPURequestAdapterOptions options = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
        options.compatibleSurface = d->surface;
        options.powerPreference = WGPUPowerPreference_HighPerformance;
        WGPURequestAdapterCallbackInfo adapter_callback = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
        adapter_callback.mode = WGPUCallbackMode_AllowSpontaneous;
        adapter_callback.callback = on_adapter;
        adapter_callback.userdata1 = &d->adapter;
        adapter_callback.userdata2 = &quiet;
        wgpuInstanceRequestAdapter(d->instance, &options, adapter_callback);
        if (!d->adapter)
            wgpuInstanceProcessEvents(d->instance);
        if (!d->adapter)
            reason = ZR_GPU_FAIL_NO_ADAPTER;
    }
    if (reason) {
        if (d->surface)
            wgpuSurfaceRelease(d->surface);
        wgpuInstanceRelease(d->instance);
        d->surface = nullptr;
        d->instance = nullptr;
    }
    return reason;
}

#ifdef _WIN32
using DxcCacheConfigureFn = void (*)(const char *, const char *);
using DxcCacheStatsFn = void (*)(uint64_t *, uint64_t *, uint64_t *);

SDL_SharedObject *g_dxc_cache_lib = nullptr;
DxcCacheStatsFn g_dxc_cache_stats = nullptr;

/* Configures zohar-dxc-cache.dll beside the executable when present and not disabled via
 * ZOHAR_DXC_CACHE=0. Writes the proxy DLL path to out_path and returns true on success. */
bool prepare_dxc_cache_proxy(const char *real_dxc_path, char *out_path, size_t out_size) {
    const char *env = std::getenv("ZOHAR_DXC_CACHE");
    if (env && env[0] == '0')
        return false;
    char proxy_path[1024] = "";
    if (zp_path(ZP_PATH_EXECUTABLE, proxy_path, sizeof(proxy_path)) != Z_OK)
        return false;
    std::strncat(proxy_path, "zohar-dxc-cache.dll", sizeof(proxy_path) - std::strlen(proxy_path) - 1);
    if (!SDL_GetPathInfo(proxy_path, nullptr))
        return false;
    char cache_dir[1024] = "";
    if (zp_path(ZP_PATH_CACHE, cache_dir, sizeof(cache_dir)) != Z_OK || !cache_dir[0])
        return false;
    const size_t cache_len = std::strlen(cache_dir);
    if (cache_dir[cache_len - 1] != '/' && cache_dir[cache_len - 1] != '\\')
        std::strncat(cache_dir, "/", sizeof(cache_dir) - cache_len - 1);
    std::strncat(cache_dir, "dxil", sizeof(cache_dir) - std::strlen(cache_dir) - 1);
    if (!g_dxc_cache_lib)
        g_dxc_cache_lib = SDL_LoadObject(proxy_path);
    if (!g_dxc_cache_lib)
        return false;
    auto configure =
        reinterpret_cast<DxcCacheConfigureFn>(SDL_LoadFunction(g_dxc_cache_lib, "zohar_dxc_cache_configure"));
    if (!configure)
        return false;
    configure(real_dxc_path, cache_dir);
    g_dxc_cache_stats =
        reinterpret_cast<DxcCacheStatsFn>(SDL_LoadFunction(g_dxc_cache_lib, "zohar_dxc_cache_stats"));
    std::snprintf(out_path, out_size, "%s", proxy_path);
    zlog_write(log_channel(), ZLOG_INFO, "DXIL shader cache enabled (%s)", cache_dir);
    return true;
}

void log_dxc_cache_stats(const ZrGpuDevice *d) {
    if (!g_dxc_cache_stats || !d || std::strcmp(d->info.backend, "dx12") != 0)
        return;
    uint64_t hits = 0, misses = 0, writes = 0;
    g_dxc_cache_stats(&hits, &misses, &writes);
    if (hits > 0 || misses > 0) {
        zlog_write(log_channel(), ZLOG_INFO, "DXIL shader cache: %llu hits, %llu misses, %llu written",
                   static_cast<unsigned long long>(hits), static_cast<unsigned long long>(misses),
                   static_cast<unsigned long long>(writes));
    }
}
#endif

} // namespace

void zr_gpu_last_failure(ZrGpuFailure *out) {
    *out = g_failure;
}

static ZrGpuDevice *create_device(const ZpNativeHandle *native_window, int width, int height,
                                  int backend_preference, bool timers) {
#ifdef __ANDROID__
    zr_vk_cache::use(timers ? "game" : "menus");
#endif
#ifdef _WIN32
    /* On Windows, prefer Direct3D 12 by default when dxcompiler.dll is beside the program, falling
     * back to Vulkan if DX12 is unavailable or fails to initialize. Vulkan remains selectable. */
    if (backend_preference == ZR_GPU_BACKEND_DEFAULT) {
        char probe_dxc[1024] = "";
        if (zp_path(ZP_PATH_EXECUTABLE, probe_dxc, sizeof(probe_dxc)) == Z_OK)
            std::strncat(probe_dxc, "dxcompiler.dll", sizeof(probe_dxc) - std::strlen(probe_dxc) - 1);
        if (probe_dxc[0] && SDL_GetPathInfo(probe_dxc, nullptr)) {
            if (ZrGpuDevice *dx12 = create_device(native_window, width, height, ZR_GPU_BACKEND_DX12, timers))
                return dx12;
            zlog_write(log_channel(), ZLOG_WARN, "Direct3D 12 could not be started: trying Vulkan");
            backend_preference = ZR_GPU_BACKEND_VULKAN;
        }
    }
#endif
    g_failure = {};
    ZrGpuDevice *d = new ZrGpuDevice();
    wgpuSetLogCallback(on_log, nullptr);
    wgpuSetLogLevel(WGPULogLevel_Warn);

    WGPUInstanceExtras extras = {};
    extras.chain.sType = static_cast<WGPUSType>(WGPUSType_InstanceExtras);
    switch (backend_preference) {
    case ZR_GPU_BACKEND_VULKAN: extras.backends = WGPUInstanceBackend_Vulkan; break;
    case ZR_GPU_BACKEND_METAL: extras.backends = WGPUInstanceBackend_Metal; break;
    case ZR_GPU_BACKEND_DX12: extras.backends = WGPUInstanceBackend_DX12; break;
    default: extras.backends = WGPUInstanceBackend_Vulkan | WGPUInstanceBackend_DX12 | WGPUInstanceBackend_Metal; break;
    }
    /* The library always checks the calls it receives. The system's own validation layers are
     * extra and only wanted while debugging the layer itself. */
    const char *validation = std::getenv("ZOHAR_GPU_VALIDATION");
    extras.flags = (validation && validation[0] == '1') ? WGPUInstanceFlag_Validation : WGPUInstanceFlag_Empty;
#ifdef _WIN32
    /* Direct3D 12 compiles the shaders with DXC, from the dxcompiler.dll that the Windows archive
     * carries beside the program. The FXC of Windows itself fails on the scene renderer's shaders
     * or takes minutes over them, so without the file Direct3D 12 is not used. */
    static char dxc_path[1024] = "";
    static char dxc_proxy_path[1024] = "";
    if (extras.backends & WGPUInstanceBackend_DX12) {
        dxc_path[0] = '\0';
        if (zp_path(ZP_PATH_EXECUTABLE, dxc_path, sizeof(dxc_path)) == Z_OK)
            std::strncat(dxc_path, "dxcompiler.dll", sizeof(dxc_path) - std::strlen(dxc_path) - 1);
        if (dxc_path[0] && SDL_GetPathInfo(dxc_path, nullptr)) {
            extras.dx12ShaderCompiler = WGPUDx12Compiler_Dxc;
            if (prepare_dxc_cache_proxy(dxc_path, dxc_proxy_path, sizeof(dxc_proxy_path)))
                extras.dxcPath = sv(dxc_proxy_path);
            else
                extras.dxcPath = sv(dxc_path);
        } else if (extras.backends == WGPUInstanceBackend_DX12) {
            note_failure(ZR_GPU_FAIL_SHADER_COMPILER, nullptr, "dx12", "dxcompiler.dll");
            zr_gpu_destroy(d);
            return nullptr;
        } else {
            zlog_write(log_channel(), ZLOG_WARN, "dxcompiler.dll is not beside the program (%s): Direct3D 12 is not used",
                       dxc_path);
            extras.backends &= ~WGPUInstanceBackend_DX12;
        }
    }
#endif
    bool limited = false;
#if defined(__linux__) && !defined(__ANDROID__)
    if (extras.backends & WGPUInstanceBackend_Vulkan)
        limited = limit_vulkan_drivers();
#endif
    int reason = open_adapter(d, native_window, extras, limited);
#if defined(__linux__) && !defined(__ANDROID__)
    /* No adapter among the limited drivers: every driver, the software ones too. */
    if (limited) {
        unsetenv("VK_LOADER_DRIVERS_SELECT");
        if (reason) {
            zlog_write(log_channel(), ZLOG_INFO, "no adapter among the limited Vulkan drivers: trying all of them");
            reason = open_adapter(d, native_window, extras, false);
        }
    }
#endif
    if (reason) {
        note_failure(reason, nullptr, nullptr, nullptr);
        zr_gpu_destroy(d);
        return nullptr;
    }

    WGPUAdapterInfo adapter_info = WGPU_ADAPTER_INFO_INIT;
    if (wgpuAdapterGetInfo(d->adapter, &adapter_info) == WGPUStatus_Success) {
        std::snprintf(d->info.adapter, sizeof(d->info.adapter), "%.*s", static_cast<int>(adapter_info.device.length),
                      adapter_info.device.data ? adapter_info.device.data : "");
        const char *backend = "other";
        switch (adapter_info.backendType) {
        case WGPUBackendType_Vulkan: backend = "vulkan"; break;
        case WGPUBackendType_Metal: backend = "metal"; break;
        case WGPUBackendType_D3D12: backend = "dx12"; break;
        default: break;
        }
        std::snprintf(d->info.backend, sizeof(d->info.backend), "%s", backend);
        wgpuAdapterInfoFreeMembers(adapter_info);
    }

    /* Ask for what the adapter has: the defaults of the full feature level can exceed an older adapter. */
    WGPULimits limits = WGPU_LIMITS_INIT;
    wgpuAdapterGetLimits(d->adapter, &limits);
    if (const char *missing = missing_required_feature(limits)) {
        note_failure(ZR_GPU_FAIL_FEATURE, d->info.adapter, d->info.backend, missing);
        zr_gpu_destroy(d);
        return nullptr;
    }
    d->info.max_texture_size = limits.maxTextureDimension2D;
    WGPUDeviceDescriptor device_desc = WGPU_DEVICE_DESCRIPTOR_INIT;
    device_desc.requiredLimits = &limits;
    /* Draw parameters as immediate data spare a bind group change per draw. ZOHAR_GPU_IMMEDIATES=0
     * keeps them in a uniform buffer, as on adapters without the feature. */
    const WGPUFeatureName immediates_feature = static_cast<WGPUFeatureName>(WGPUNativeFeature_Immediates);
    const char *immediates = std::getenv("ZOHAR_GPU_IMMEDIATES");
    d->immediates = !(immediates && immediates[0] == '0') && wgpuAdapterHasFeature(d->adapter, immediates_feature) &&
                    limits.maxImmediateSize != WGPU_LIMIT_U32_UNDEFINED &&
                    limits.maxImmediateSize >= sizeof(DrawUniform);
    WGPUFeatureName features[6];
    size_t feature_count = 0;
    if (d->immediates)
        features[feature_count++] = immediates_feature;
    /* Triangles drawn as their edges, for the wireframe of the debug views only. */
    const WGPUFeatureName lines_feature = static_cast<WGPUFeatureName>(WGPUNativeFeature_PolygonModeLine);
    const char *polygon_lines = std::getenv("ZOHAR_GPU_POLYGON_LINES");
    d->polygon_lines =
        !(polygon_lines && polygon_lines[0] == '0') && wgpuAdapterHasFeature(d->adapter, lines_feature);
    if (d->polygon_lines)
        features[feature_count++] = lines_feature;
    /* Timestamps measure the device time of compute work and of the passes, for the statistics.
     * Nothing in the drawing uses them. */
    /* Many draws with one call, for the shadow passes (shadow_run). The second feature says that the library does not
     * take the call apart again. On a phone recording a draw costs the processor more than drawing it costs the card;
     * elsewhere it stays as it was. ZOHAR_MULTI_DRAW=0 or 1 overrides it. */
    {
        const bool wanted = zr_phone_way("ZOHAR_MULTI_DRAW");
        const WGPUFeatureName whole = static_cast<WGPUFeatureName>(WGPUNativeFeature_MultiDrawIndirectCount);
        const bool first = wgpuAdapterHasFeature(d->adapter, WGPUFeatureName_IndirectFirstInstance);
        const bool many = wgpuAdapterHasFeature(d->adapter, whole);
        /* On Direct3D 12 the number of an instance leaves out the first one that a list names (wgpu 29). */
        d->multi_draw = wanted && first && many && std::strcmp(d->info.backend, "dx12") != 0;
        if (d->multi_draw) {
            features[feature_count++] = WGPUFeatureName_IndirectFirstInstance;
            features[feature_count++] = whole;
        }
        if (wanted)
            zlog_write(log_channel(), ZLOG_INFO, "shadow draws: %s", d->multi_draw ? "many with one call"
                       : first ? "one by one, the card takes no list of draws" : "one by one, the card's lists have no first instance");
    }
    const bool timestamps = wgpuAdapterHasFeature(d->adapter, WGPUFeatureName_TimestampQuery);
    if (timestamps)
        features[feature_count++] = WGPUFeatureName_TimestampQuery;
    /* Compressed textures take a quarter of the memory of RGBA (the launcher's pictures). */
    d->bc7 = wgpuAdapterHasFeature(d->adapter, WGPUFeatureName_TextureCompressionBC);
    if (d->bc7)
        features[feature_count++] = WGPUFeatureName_TextureCompressionBC;
    device_desc.requiredFeatureCount = feature_count;
    device_desc.requiredFeatures = features;
    read_compute_caps(limits, timestamps, d->compute);
    device_desc.uncapturedErrorCallbackInfo.callback = on_error;
    device_desc.uncapturedErrorCallbackInfo.userdata1 = d;
    device_desc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    device_desc.deviceLostCallbackInfo.callback = on_lost;
    WGPURequestDeviceCallbackInfo device_callback = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    device_callback.mode = WGPUCallbackMode_AllowSpontaneous;
    device_callback.callback = on_device;
    device_callback.userdata1 = &d->device;
    /* Where the upload memory lands.
     *
     * The graphics library takes its upload memory, the staging behind every queue write, in
     * blocks of 64 MiB from the memory type that is both device local and host visible when the
     * adapter has one, and from host memory only when that type's heap has no room. On a
     * discrete adapter without a resizable window into video memory, that heap is a window of
     * a few hundred megabytes that all processes of the machine share. Measured on such an
     * adapter (256 MiB window): the first two processes that place a block there copy into it
     * at the rate of host memory, about 6 GiB/s, the third at 12 MiB/s for its whole life, and
     * later ones get host memory. One game alone is in the first case.
     *
     * The cure is small blocks, which the library offers as memory hints from the version
     * after 29.0.1.1 on: they are asked for when the header has them. Two other cures were
     * tried and are not here. Holding the window's free memory from a device of our own made
     * the creation of graphics devices fail in other processes. Creating the device again
     * while a slow one still held its block gave a fast device only until the slow one was
     * released: the library tries the window again for every new block.
     *
     * So the rate is measured and reported, and a slow start is named in the log. */
#if defined(ZOHAR_WGPU_HAS_MEMORY_HINTS)
    WGPUDeviceExtras device_extras = {};
    device_extras.chain.sType = static_cast<WGPUSType>(WGPUSType_DeviceExtras);
    device_extras.memoryHints = WGPUMemoryHints_MemoryUsage;
    device_desc.nextInChain = &device_extras.chain;
#endif
    wgpuAdapterRequestDevice(d->adapter, &device_desc, device_callback);
    if (!d->device)
        wgpuInstanceProcessEvents(d->instance);
    if (!d->device) {
        note_failure(ZR_GPU_FAIL_DEVICE, d->info.adapter, d->info.backend, nullptr);
        zr_gpu_destroy(d);
        return nullptr;
    }
    d->queue = wgpuDeviceGetQueue(d->device);
    d->upload_rate_mib_s = measure_upload_rate(d);
    g_upload_probe_mib_s.store(std::max<uint32_t>(d->upload_rate_mib_s, 1), std::memory_order_relaxed);
    if (d->upload_rate_mib_s < kSlowUploadMibPerSecond)
        zlog_write(log_channel(), ZLOG_WARN,
                   "uploads run at %u MiB/s, far below the rate of host memory: the graphics library's upload "
                   "memory landed badly in the mappable window of video memory, which other programs are using "
                   "too. This run will be slow. Starting it again when fewer programs use the graphics card, or "
                   "turning on the resizable window (Resizable BAR) in the firmware, avoids it",
                   d->upload_rate_mib_s);
    create_shared_objects(d);
    /* The limits claim compute shaders: the library must build one. */
    if (!probe_compute(d)) {
        note_failure(ZR_GPU_FAIL_FEATURE, d->info.adapter, d->info.backend,
                     "compute shaders (the graphics library cannot build a compute pipeline)");
        zr_gpu_destroy(d);
        return nullptr;
    }
    if (timers && d->compute.timestamps) {
        WGPUQuerySetDescriptor query_desc = WGPU_QUERY_SET_DESCRIPTOR_INIT;
        query_desc.type = WGPUQueryType_Timestamp;
        query_desc.count = 2;
        d->span_set = wgpuDeviceCreateQuerySet(d->device, &query_desc);
        d->span_resolve = make_buffer(d, 16, WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
        for (SpanSlot &slot : d->span_slots)
            slot.buffer = make_buffer(d, 16, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    }
    if (timers && wgpuDeviceHasFeature(d->device, WGPUFeatureName_TimestampQuery)) {
        WGPUQuerySetDescriptor query_desc = WGPU_QUERY_SET_DESCRIPTOR_INIT;
        query_desc.type = WGPUQueryType_Timestamp;
        query_desc.count = kTimingQueries;
        d->timing_set = wgpuDeviceCreateQuerySet(d->device, &query_desc);
        d->timing_resolve = make_buffer(d, kTimingQueries * 8ull, WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
        for (TimingSlot &slot : d->timing_slots)
            slot.buffer = make_buffer(d, kTimingQueries * 8ull, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    }
    d->surface_width = width;
    d->surface_height = height;
    configure_surface(d);
    zlog_write(log_channel(), ZLOG_INFO,
               "adapter: %s (%s), largest texture %u, draw parameters %s, uploads at %u MiB/s", d->info.adapter,
               d->info.backend, d->info.max_texture_size, d->immediates ? "as immediate data" : "in a uniform buffer",
               d->upload_rate_mib_s);
    const ZrGpuComputeCaps &c = d->compute;
    zlog_write(log_channel(), ZLOG_INFO,
               "compute: timestamps %s, %u storage buffers of up to %llu MiB per stage, buffers up to %llu "
               "MiB, uniform bindings up to %llu KiB, %u bind groups of %u bindings (0: not reported), "
               "workgroups of %u invocations (%u along x) with %u KiB of shared memory, %u per dispatch axis",
               c.timestamps ? "yes" : "no", c.max_storage_buffers,
               static_cast<unsigned long long>(c.max_storage_binding_bytes >> 20),
               static_cast<unsigned long long>(c.max_buffer_bytes >> 20),
               static_cast<unsigned long long>(c.max_uniform_binding_bytes >> 10), c.max_bind_groups,
               c.max_bindings_per_group, c.max_workgroup_invocations, c.max_workgroup_size_x,
               c.max_workgroup_storage_bytes >> 10, c.max_workgroups_per_dimension);
    return d;
}

ZrGpuDevice *zr_gpu_create(const ZpNativeHandle *native_window, int width, int height, int backend_preference) {
    return create_device(native_window, width, height, backend_preference, true);
}

ZrGpuDevice *zr_gpu_create_for_menus(const ZpNativeHandle *native_window, int width, int height,
                                     int backend_preference) {
    return create_device(native_window, width, height, backend_preference, false);
}

void zr_gpu_destroy(ZrGpuDevice *d) {
    if (!d)
        return;
    if (d->device) {
        for (const Cmd &cmd : d->commands) {
            if (cmd.group)
                wgpuBindGroupRelease(cmd.group);
        }
        d->commands.clear();
        zr_gpu_styled_destroy(d->styled);
        d->styled = nullptr;
        for (auto &entry : d->pipelines)
            delete entry.second;
        for (auto &entry : d->handles)
            if (entry.second)
                wgpuRenderPipelineRelease(entry.second);
        if (d->default_pbr_rmh)
            zr_gpu_texture_destroy(d, d->default_pbr_rmh);
        if (d->default_normal)
            zr_gpu_texture_destroy(d, d->default_normal);
        if (d->white)
            zr_gpu_texture_destroy(d, d->white);
        if (d->blit_pipeline)
            wgpuRenderPipelineRelease(d->blit_pipeline);
        if (d->ui_pipeline)
            wgpuRenderPipelineRelease(d->ui_pipeline);
        for (WGPUBuffer buffer :
             {d->vertex_stream.buffer, d->index_stream.buffer, d->surface_stream.buffer, d->second_stream.buffer,
              d->uniform_buffer,
              d->ui_vertex_buffer, d->ui_index_buffer, d->ui_uniform_buffer, d->blit_uniform_buffer,
              d->shadow_args_buffer}) {
            if (buffer)
                wgpuBufferRelease(buffer);
        }
        for (auto &pair : d->pair_groups)
            wgpuBindGroupRelease(pair.second);
        d->pair_groups.clear();
        if (d->uniform_group)
            wgpuBindGroupRelease(d->uniform_group);
        if (d->ui_uniform_group)
            wgpuBindGroupRelease(d->ui_uniform_group);
        if (d->blit_uniform_group)
            wgpuBindGroupRelease(d->blit_uniform_group);
        for (WGPUSampler sampler : d->samplers) {
            if (sampler)
                wgpuSamplerRelease(sampler);
        }
        if (d->shadow_compare_sampler)
            wgpuSamplerRelease(d->shadow_compare_sampler);
        for (WGPUPipelineLayout layout : {d->draw_layout, d->depth_layout, d->blit_layout, d->ui_layout}) {
            if (layout)
                wgpuPipelineLayoutRelease(layout);
        }
        for (WGPUBindGroupLayout layout :
             {d->uniform_layout, d->texture_layout, d->ui_uniform_layout, d->blit_uniform_layout}) {
            if (layout)
                wgpuBindGroupLayoutRelease(layout);
        }
        if (d->draw_shader)
            wgpuShaderModuleRelease(d->draw_shader);
        for (WGPUShaderModule module : d->output_shaders) {
            if (module)
                wgpuShaderModuleRelease(module);
        }
        for (WGPUShaderModule module : d->lit_output_shaders) {
            if (module)
                wgpuShaderModuleRelease(module);
        }
        if (d->lit_shader)
            wgpuShaderModuleRelease(d->lit_shader);
        /* Released once: the blank shadow map's destruction below releases a group made with it. */
        if (d->lighting_group)
            wgpuBindGroupRelease(d->lighting_group);
        d->lighting_group = nullptr;
        d->lighting_group_map = nullptr;
        if (d->lighting_buffer)
            wgpuBufferRelease(d->lighting_buffer);
        if (d->lit_layout)
            wgpuPipelineLayoutRelease(d->lit_layout);
        if (d->lighting_layout)
            wgpuBindGroupLayoutRelease(d->lighting_layout);
        for (auto &slot : d->occlusion_groups) {
            if (slot.group)
                wgpuBindGroupRelease(slot.group);
            slot = {};
        }
        d->occlusion_group_active = nullptr;
        d->occlusion_group_next = 0;
        d->occlusion_factor = d->occlusion_distance = nullptr;
        if (d->occlusion_uniform)
            wgpuBufferRelease(d->occlusion_uniform);
        if (d->draw_occlude_layout)
            wgpuPipelineLayoutRelease(d->draw_occlude_layout);
        if (d->lit_occlude_layout)
            wgpuPipelineLayoutRelease(d->lit_occlude_layout);
        if (d->occlusion_layout)
            wgpuBindGroupLayoutRelease(d->occlusion_layout);
        if (d->draw_occlude_shader)
            wgpuShaderModuleRelease(d->draw_occlude_shader);
        if (d->lit_occlude_shader)
            wgpuShaderModuleRelease(d->lit_occlude_shader);
        for (auto &slot : d->soft_depth_groups) {
            if (slot.group)
                wgpuBindGroupRelease(slot.group);
            slot = {};
        }
        d->soft_depth_group_active = nullptr;
        d->soft_depth_group_next = 0;
        d->soft_depth = nullptr;
        if (d->soft_depth_uniform)
            wgpuBufferRelease(d->soft_depth_uniform);
        if (d->draw_soft_layout)
            wgpuPipelineLayoutRelease(d->draw_soft_layout);
        if (d->soft_depth_layout)
            wgpuBindGroupLayoutRelease(d->soft_depth_layout);
        if (d->draw_soft_shader)
            wgpuShaderModuleRelease(d->draw_soft_shader);
        zr_gpu_shadow_map_destroy(d, d->shadow_blank);
        if (d->shadow_receive_buffer)
            wgpuBufferRelease(d->shadow_receive_buffer);
        if (d->shadow_group)
            wgpuBindGroupRelease(d->shadow_group);
        for (WGPUBuffer buffer : d->shadow_buffers) {
            if (buffer)
                wgpuBufferRelease(buffer);
        }
        for (int w = 0; w < 2; w++) {
            for (int t = 0; t < 2; t++) {
                for (WGPURenderPipeline pipeline : d->shadow_pipelines[w][t]) {
                    if (pipeline)
                        wgpuRenderPipelineRelease(pipeline);
                }
            }
        }
        for (WGPURenderPipeline pipeline : d->shadow_max_pipelines) {
            if (pipeline)
                wgpuRenderPipelineRelease(pipeline);
        }
        if (d->shadow_max_pipeline_layout)
            wgpuPipelineLayoutRelease(d->shadow_max_pipeline_layout);
        if (d->shadow_pipeline_layout)
            wgpuPipelineLayoutRelease(d->shadow_pipeline_layout);
        if (d->shadow_layout)
            wgpuBindGroupLayoutRelease(d->shadow_layout);
        if (d->shadow_touched_layout)
            wgpuBindGroupLayoutRelease(d->shadow_touched_layout);
        if (d->shadow_shader)
            wgpuShaderModuleRelease(d->shadow_shader);
        for (int t = 0; t < 2; t++) {
            for (WGPURenderPipeline pipeline : d->shadow_receiver_pipelines[t]) {
                if (pipeline)
                    wgpuRenderPipelineRelease(pipeline);
            }
        }
        if (d->shadow_receiver_pipeline_layout)
            wgpuPipelineLayoutRelease(d->shadow_receiver_pipeline_layout);
        if (d->shadow_receiver_tiles_layout)
            wgpuBindGroupLayoutRelease(d->shadow_receiver_tiles_layout);
        if (d->shadow_receiver_shader)
            wgpuShaderModuleRelease(d->shadow_receiver_shader);
        for (int k = 0; k < 2; k++) {
            if (d->shadow_tiles_pipelines[k])
                wgpuComputePipelineRelease(d->shadow_tiles_pipelines[k]);
            if (d->shadow_tiles_pipeline_layouts[k])
                wgpuPipelineLayoutRelease(d->shadow_tiles_pipeline_layouts[k]);
            if (d->shadow_tiles_layouts[k])
                wgpuBindGroupLayoutRelease(d->shadow_tiles_layouts[k]);
        }
        if (d->shadow_tiles_shader)
            wgpuShaderModuleRelease(d->shadow_tiles_shader);
        for (WGPUShaderModule module : d->view_shaders) {
            if (module)
                wgpuShaderModuleRelease(module);
        }
        if (d->resolve_shader)
            wgpuShaderModuleRelease(d->resolve_shader);
        for (int k = 0; k < 2; k++) {
            if (d->resolve_pipelines[k])
                wgpuRenderPipelineRelease(d->resolve_pipelines[k]);
            if (d->resolve_pipeline_layouts[k])
                wgpuPipelineLayoutRelease(d->resolve_pipeline_layouts[k]);
            if (d->resolve_layouts[k])
                wgpuBindGroupLayoutRelease(d->resolve_layouts[k]);
        }
        for (WGPUBuffer buffer : d->resolve_uniforms) {
            if (buffer)
                wgpuBufferRelease(buffer);
        }
        for (auto &entry : d->image_groups) {
            if (entry.group)
                wgpuBindGroupRelease(entry.group);
            entry = {};
        }
        d->image_group_clock = 0;
        if (d->image_uniforms)
            wgpuBufferRelease(d->image_uniforms);
        if (d->present_shader)
            wgpuShaderModuleRelease(d->present_shader);
        if (d->timestamp_set)
            wgpuQuerySetRelease(d->timestamp_set);
        if (d->span_set)
            wgpuQuerySetRelease(d->span_set);
        for (SpanSlot &slot : d->span_slots) {
            if (slot.buffer) {
                if (slot.state.load() == 2)
                    wgpuBufferUnmap(slot.buffer);
                wgpuBufferRelease(slot.buffer);
            }
        }
        if (d->timing_set)
            wgpuQuerySetRelease(d->timing_set);
        if (d->timing_resolve)
            wgpuBufferRelease(d->timing_resolve);
        for (TimingSlot &slot : d->timing_slots) {
            if (slot.buffer) {
                if (slot.state.load() == 2)
                    wgpuBufferUnmap(slot.buffer);
                wgpuBufferRelease(slot.buffer);
            }
        }
        for (ReadbackSlot &slot : d->readback_slots) {
            if (slot.buffer) {
                if (slot.state.load() == 2)
                    wgpuBufferUnmap(slot.buffer);
                wgpuBufferRelease(slot.buffer);
            }
        }
        if (d->span_resolve)
            wgpuBufferRelease(d->span_resolve);
        for (WGPUBuffer buffer : {d->timestamp_resolve, d->timestamp_read}) {
            if (buffer) {
                wgpuBufferDestroy(buffer);
                wgpuBufferRelease(buffer);
            }
        }
        if (d->surface && d->surface_configured)
            wgpuSurfaceUnconfigure(d->surface);
        wgpuQueueRelease(d->queue);
        wgpuDeviceRelease(d->device);
    }
    if (d->adapter)
        wgpuAdapterRelease(d->adapter);
    if (d->surface)
        wgpuSurfaceRelease(d->surface);
    if (d->instance)
        wgpuInstanceRelease(d->instance);
    delete d;
}

void zr_gpu_get_info(ZrGpuDevice *d, ZrGpuInfo *out) {
    *out = d->info;
}

void zr_gpu_keep_programs(void) {
#ifdef __ANDROID__
    zr_vk_cache::save_now();
#endif
}

uint32_t zr_gpu_upload_probe_mib_s(void) {
    return g_upload_probe_mib_s.load(std::memory_order_relaxed);
}

void zr_gpu_upload_timing(ZrGpuUploadTiming *out) {
    if (!out)
        return;
    out->writes = g_upload_timing.writes.load(std::memory_order_relaxed);
    out->bytes = g_upload_timing.bytes.load(std::memory_order_relaxed);
    out->ns = g_upload_timing.ns.load(std::memory_order_relaxed);
}

uint64_t zr_gpu_error_count(ZrGpuDevice *d) {
    return d->errors.load();
}

void zr_gpu_resize(ZrGpuDevice *d, int width, int height) {
    if (width == d->surface_width && height == d->surface_height)
        return;
    d->surface_width = width;
    d->surface_height = height;
    configure_surface(d);
}

bool zr_gpu_set_window(ZrGpuDevice *d, const ZpNativeHandle *native_window, int width, int height) {
    if (!d || !d->instance || !d->device)
        return false;
    if (d->surface) {
        /* The frames in flight end before the surface they were made for goes. */
        wgpuDevicePoll(d->device, true, nullptr);
        d->frames_in_flight.clear();
        if (d->surface_configured)
            wgpuSurfaceUnconfigure(d->surface);
        wgpuSurfaceRelease(d->surface);
        d->surface = nullptr;
        d->surface_configured = false;
        zlog_write(log_channel(), ZLOG_INFO, "the window's surface was let go of");
#ifdef __ANDROID__
        zr_vk_cache::save_soon(true); /* the system may end the program from now on */
#endif
    }
    if (!native_window || native_window->kind == ZP_NATIVE_NONE)
        return true;
    d->surface = make_surface(d->instance, native_window);
    if (!d->surface) {
        zlog_write(log_channel(), ZLOG_ERROR, "the window's new surface could not be made");
        return false;
    }
    d->surface_width = width;
    d->surface_height = height;
    configure_surface(d);
    zlog_write(log_channel(), ZLOG_INFO, "the window's new surface is %d x %d", width, height);
    return d->surface_configured;
}

void zr_gpu_set_vsync(ZrGpuDevice *d, bool enabled) {
    zr_gpu_set_vsync_mode(d, enabled ? ZR_VSYNC_ON : ZR_VSYNC_OFF);
}

void zr_gpu_set_vsync_mode(ZrGpuDevice *d, int vsync) {
    if (d->vsync == vsync)
        return;
    d->vsync = vsync;
    configure_surface(d);
}

int zr_gpu_present_mode(ZrGpuDevice *d) {
    return d->surface_configured ? d->present_mode : -1;
}

void zr_gpu_set_hdr(ZrGpuDevice *d, int mode, bool display_hdr, float paper_white) {
    if (!d)
        return;
    if (mode < ZR_HDR_OFF || mode > ZR_HDR_ON)
        mode = ZR_HDR_OFF;
    paper_white = std::isfinite(paper_white) ? std::clamp(paper_white, 80.0f, 480.0f) : 200.0f;
    const bool old_want = d->hdr_mode == ZR_HDR_ON || (d->hdr_mode == ZR_HDR_AUTO && d->hdr_display);
    const bool new_want = mode == ZR_HDR_ON || (mode == ZR_HDR_AUTO && display_hdr);
    const bool display_changed = d->hdr_display != display_hdr;
    d->hdr_mode = mode;
    d->hdr_display = display_hdr;
    d->hdr_paper_white = paper_white;
    if (d->surface && d->surface_configured && (old_want != new_want || (new_want && display_changed)))
        configure_surface(d);
}

bool zr_gpu_hdr_active(const ZrGpuDevice *d) {
    return d && d->hdr_active.load(std::memory_order_relaxed);
}

int zr_gpu_present_mode_choose(int vsync, const int *available, int count) {
    static const int kOff[] = {ZR_GPU_PRESENT_IMMEDIATE, ZR_GPU_PRESENT_MAILBOX};
    static const int kAdaptive[] = {ZR_GPU_PRESENT_FIFO_RELAXED};
    const int *order = nullptr;
    int order_count = 0;
    if (vsync == ZR_VSYNC_OFF) {
        order = kOff;
        order_count = 2;
    } else if (vsync == ZR_VSYNC_ADAPTIVE) {
        order = kAdaptive;
        order_count = 1;
    }
    for (int i = 0; i < order_count; i++) {
        for (int j = 0; j < count; j++) {
            if (available[j] == order[i])
                return order[i];
        }
    }
    return ZR_GPU_PRESENT_FIFO;
}

const char *zr_gpu_present_mode_name(int mode) {
    switch (mode) {
    case ZR_GPU_PRESENT_FIFO: return "fifo";
    case ZR_GPU_PRESENT_FIFO_RELAXED: return "relaxed fifo";
    case ZR_GPU_PRESENT_MAILBOX: return "mailbox";
    case ZR_GPU_PRESENT_IMMEDIATE: return "immediate";
    default: return "none";
    }
}

int zr_gpu_format_bytes(int format) {
    switch (format) {
    case ZR_GPU_FORMAT_RGBA16F:
    case ZR_GPU_FORMAT_RG32UI: return 8;
    case ZR_GPU_FORMAT_RG8:
    case ZR_GPU_FORMAT_R16UI: return 2;
    case ZR_GPU_FORMAT_BC7:
    case ZR_GPU_FORMAT_BC1:
    case ZR_GPU_FORMAT_BC2:
    case ZR_GPU_FORMAT_BC3:
    case ZR_GPU_FORMAT_BC4:
    case ZR_GPU_FORMAT_BC5:
    case ZR_GPU_FORMAT_R8: return 1;
    default: return 4;
    }
}

int zr_gpu_output_format(int kind) {
    switch (kind) {
    case ZR_GPU_OUTPUT_MOTION: return ZR_GPU_FORMAT_RG16F;
    case ZR_GPU_OUTPUT_NORMAL: return ZR_GPU_FORMAT_RGB10A2;
    case ZR_GPU_OUTPUT_ID: return ZR_GPU_FORMAT_RG32UI;
    case ZR_GPU_OUTPUT_REFLECT: return ZR_GPU_FORMAT_RG8;
    case ZR_GPU_OUTPUT_CONTACT: return ZR_GPU_FORMAT_R16UI;
    default: return ZR_GPU_FORMAT_RGBA8;
    }
}

namespace {

uint32_t bc_block_bytes(int format) {
    switch (format) {
    case ZR_GPU_FORMAT_BC1:
    case ZR_GPU_FORMAT_BC4: return 8;
    case ZR_GPU_FORMAT_BC2:
    case ZR_GPU_FORMAT_BC3:
    case ZR_GPU_FORMAT_BC5:
    case ZR_GPU_FORMAT_BC7: return 16;
    default: return 0;
    }
}

/* The bytes a texture takes with its levels. */
uint64_t texture_bytes(const ZrGpuTexture *t) {
    const uint32_t block = bc_block_bytes(t->format);
    uint64_t bytes = 0;
    for (int level = 0; level < t->levels; level++) {
        const uint64_t mw = static_cast<uint64_t>(std::max(t->width >> level, 1));
        const uint64_t mh = static_cast<uint64_t>(std::max(t->height >> level, 1));
        if (block)
            bytes += ((mw + 3u) / 4u) * ((mh + 3u) / 4u) * block;
        else
            bytes += mw * mh * static_cast<uint64_t>(zr_gpu_format_bytes(t->format));
    }
    return bytes;
}

} // namespace

ZrGpuTexture *zr_gpu_texture_create(ZrGpuDevice *d, int width, int height, int format, int usage) {
    return zr_gpu_texture_create_levels(d, width, height, format, usage, 1);
}

int zr_gpu_texture_levels(const ZrGpuTexture *t) {
    return t ? t->levels : 0;
}

ZrGpuTexture *zr_gpu_texture_create_levels(ZrGpuDevice *d, int width, int height, int format, int usage,
                                           int levels) {
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
    desc.format = library_format(format);
    desc.mipLevelCount = static_cast<uint32_t>(std::max(levels, 1));
    desc.sampleCount = 1;
    desc.usage = WGPUTextureUsage_None;
    if (usage & ZR_GPU_USAGE_SAMPLED)
        desc.usage |= WGPUTextureUsage_TextureBinding;
    if (usage & ZR_GPU_USAGE_TARGET)
        desc.usage |= WGPUTextureUsage_RenderAttachment;
    if (usage & ZR_GPU_USAGE_COPY_SOURCE)
        desc.usage |= WGPUTextureUsage_CopySrc;
    if (usage & ZR_GPU_USAGE_COPY_DEST)
        desc.usage |= WGPUTextureUsage_CopyDst;
    if (usage & ZR_GPU_USAGE_STORAGE)
        desc.usage |= WGPUTextureUsage_StorageBinding;
    const WGPUTextureFormat srgb_view_fmt = WGPUTextureFormat_RGBA8UnormSrgb;
    if (format == ZR_GPU_FORMAT_RGBA8 && (usage & ZR_GPU_USAGE_SAMPLED) && !(usage & ZR_GPU_USAGE_STORAGE)) {
        desc.viewFormatCount = 1;
        desc.viewFormats = &srgb_view_fmt;
    }
    WGPUTexture texture = wgpuDeviceCreateTexture(d->device, &desc);
    if (!texture)
        return nullptr;
    ZrGpuTexture *t = new ZrGpuTexture();
    t->texture = texture;
    t->view = wgpuTextureCreateView(texture, nullptr);
    if (format == ZR_GPU_FORMAT_DEPTH24_STENCIL8 && (usage & ZR_GPU_USAGE_SAMPLED)) {
        WGPUTextureViewDescriptor view_desc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
        view_desc.aspect = WGPUTextureAspect_DepthOnly;
        t->depth_view = wgpuTextureCreateView(texture, &view_desc);
    }
    t->width = width;
    t->height = height;
    t->levels = static_cast<int>(desc.mipLevelCount);
    t->space_width = width;
    t->space_height = height;
    t->format = format;
    t->usage = usage;
    t->alpha_high = (usage & ZR_GPU_USAGE_TARGET) || format != ZR_GPU_FORMAT_RGBA8 ? 255 : 0;
    d->live_textures++;
    d->live_texture_bytes += texture_bytes(t);
    return t;
}

void zr_gpu_texture_destroy(ZrGpuDevice *d, ZrGpuTexture *t) {
    if (!t)
        return;
    /* Recorded work may still name the texture. */
    if (!d->commands.empty()) {
        end_open_pass(d);
        flush_work(d);
    }
    if (d->occlusion_factor == t || d->occlusion_distance == t) {
        d->occlusion_factor = nullptr;
        d->occlusion_distance = nullptr;
        std::memset(d->occlusion_params, 0, sizeof(d->occlusion_params));
    }
    for (auto &slot : d->occlusion_groups) {
        if (slot.factor == t || slot.distance == t) {
            if (slot.group) {
                if (d->occlusion_group_active == slot.group)
                    d->occlusion_group_active = nullptr;
                wgpuBindGroupRelease(slot.group);
            }
            slot = {};
        }
    }
    if (d->soft_depth == t) {
        d->soft_depth = nullptr;
        std::memset(d->soft_depth_params, 0, sizeof(d->soft_depth_params));
    }
    for (auto &slot : d->soft_depth_groups) {
        if (slot.depth == t) {
            if (slot.group) {
                if (d->soft_depth_group_active == slot.group)
                    d->soft_depth_group_active = nullptr;
                wgpuBindGroupRelease(slot.group);
            }
            slot = {};
        }
    }
    for (auto &entry : d->image_groups) {
        if (!entry.group)
            continue;
        bool uses = false;
        for (int i = 0; i < entry.input_count; i++) {
            if (entry.inputs[i] == t) {
                uses = true;
                break;
            }
        }
        if (uses) {
            wgpuBindGroupRelease(entry.group);
            entry = {};
        }
    }
    for (WGPUBindGroup group : t->bind_groups) {
        if (group)
            wgpuBindGroupRelease(group);
    }
    if (t->srgb_present_group)
        wgpuBindGroupRelease(t->srgb_present_group);
    if (t->pairs) {
        for (auto it = d->pair_groups.begin(); it != d->pair_groups.end();) {
            if (it->first.first == t || it->first.second == t) {
                it->first.first->pairs--;
                if (it->first.second != it->first.first)
                    it->first.second->pairs--;
                wgpuBindGroupRelease(it->second);
                it = d->pair_groups.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (d->styled)
        zr_gpu_styled_forget_texture(d->styled, t->view);
    wgpuTextureViewRelease(t->view);
    if (t->depth_view)
        wgpuTextureViewRelease(t->depth_view);
    if (t->srgb_view)
        wgpuTextureViewRelease(t->srgb_view);
    /* Released, not destroyed: submitted work or pending queue writes may still reference the
     * texture, and the library frees it once that work completes. */
    wgpuTextureRelease(t->texture);
    d->live_textures--;
    d->live_texture_bytes -= texture_bytes(t);
    delete t;
}

void zr_gpu_trim(ZrGpuDevice *d) {
    zr_gpu_flush(d);
    zr_gpu_styled_trim(d->styled);
    wgpuDevicePoll(d->device, true, nullptr);
    d->has_pending_upload = false;
}

uint32_t zr_gpu_styled_make_textures(ZrGpuDevice *d, const ZrGpuStyledList *list, ZrGpuStyledOp *ops) {
    bool any = false;
    for (uint32_t i = 0; i < list->op_count && !any; i++)
        any = list->ops[i].kind == ZR_STYLED_SAVE_TEXTURE;
    if (!any)
        return list->op_count;
    zr_gpu_flush(d);
    if (!d->styled)
        d->styled = zr_gpu_styled_create(d->device, d->queue);
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
    std::vector<std::pair<uint32_t, uint32_t>> parts;
    zr_gpu_styled_textures(d->styled, encoder, list, parts);
    submit(d, encoder);
    uint32_t kept = 0, from = 0;
    parts.push_back({list->op_count, list->op_count});
    for (const auto &[first, end] : parts) {
        for (; from < first; from++)
            ops[kept++] = ops[from];
        from = end;
    }
    return kept;
}

void zr_gpu_texture_set_space(ZrGpuTexture *t, int width, int height) {
    if (!t)
        return;
    t->space_width = width > 0 ? width : t->width;
    t->space_height = height > 0 ? height : t->height;
}

void zr_gpu_texture_set_scale(ZrGpuTexture *t, int scale) {
    if (t)
        t->scale = std::max(scale, 1);
}

int zr_gpu_texture_scale(const ZrGpuTexture *t) {
    return t ? t->scale : 1;
}

void zr_gpu_texture_set_alpha_norm(ZrGpuTexture *t, bool norm) {
    if (!t)
        return;
    t->alpha_norm = norm;
    if (norm && t->alpha_high > 128)
        t->alpha_high = 128;
}

bool zr_gpu_texture_alpha_norm(const ZrGpuTexture *t) {
    return t && t->alpha_norm;
}

void zr_gpu_texture_set_rmh_flags(ZrGpuTexture *t, uint8_t flags) {
    if (t)
        t->rmh_flags = flags & 7u;
}

uint8_t zr_gpu_texture_rmh_flags(const ZrGpuTexture *t) {
    return t ? t->rmh_flags : 0u;
}

void zr_gpu_texture_set_pbr(ZrGpuDevice *d, ZrGpuTexture *t, ZrGpuTexture *normal, ZrGpuTexture *pbr_rmh) {
    if (!d || !t)
        return;
    if (t->pbr_normal == normal && t->pbr_rmh == pbr_rmh)
        return;
    bool had_groups = t->srgb_present_group != nullptr || t->pairs > 0;
    for (WGPUBindGroup group : t->bind_groups) {
        if (group) {
            had_groups = true;
            break;
        }
    }
    if (had_groups && !d->commands.empty()) {
        end_open_pass(d);
        flush_work(d);
    }
    t->pbr_normal = normal;
    t->pbr_rmh = pbr_rmh;
    for (WGPUBindGroup &group : t->bind_groups) {
        if (group) {
            wgpuBindGroupRelease(group);
            group = nullptr;
        }
    }
    if (t->srgb_present_group) {
        wgpuBindGroupRelease(t->srgb_present_group);
        t->srgb_present_group = nullptr;
    }
    if (t->pairs) {
        for (auto it = d->pair_groups.begin(); it != d->pair_groups.end();) {
            if (it->first.first == t) {
                it->first.first->pairs--;
                if (it->first.second != it->first.first)
                    it->first.second->pairs--;
                wgpuBindGroupRelease(it->second);
                it = d->pair_groups.erase(it);
            } else {
                ++it;
            }
        }
    }
}

float zr_gpu_tie_bias(int target, int space) {
    if (target <= 0 || space <= 0 || target == space)
        return 1.0f / 32.0f;
    const int g = std::gcd(target, space);
    return std::min(1.0f / 32.0f, static_cast<float>(g) / static_cast<float>(target) / 4.0f);
}

void zr_gpu_texture_space(const ZrGpuTexture *t, int *width, int *height) {
    if (width)
        *width = t->space_width;
    if (height)
        *height = t->space_height;
}

ZrGpuTexture *zr_gpu_texture_try_create(ZrGpuDevice *d, int width, int height, int format, int usage) {
    if (width <= 0 || height <= 0 || static_cast<uint32_t>(width) > d->info.max_texture_size ||
        static_cast<uint32_t>(height) > d->info.max_texture_size)
        return nullptr;
    /* ZOHAR_GPU_TARGET_LIMIT=N refuses targets of more than N pixels, as a card short of memory
     * would: for tests of the fallback. */
    if (const char *limit = std::getenv("ZOHAR_GPU_TARGET_LIMIT")) {
        if (static_cast<int64_t>(width) * height > std::atoll(limit))
            return nullptr;
    }
    wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_OutOfMemory);
    wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    ZrGpuTexture *t = zr_gpu_texture_create(d, width, height, format, usage);
    const bool valid = scope_passed(d);
    const bool memory = scope_passed(d);
    if (!valid || !memory) {
        zr_gpu_texture_destroy(d, t);
        return nullptr;
    }
    return t;
}

WGPUTexture zr_gpu_texture_object(ZrGpuTexture *t) {
    return t ? t->texture : nullptr;
}

WGPUTextureView zr_gpu_texture_view(ZrGpuTexture *t) {
    return t ? t->view : nullptr;
}

bool zr_gpu_texture_single(const ZrGpuTexture *t) {
    return t && t->format == ZR_GPU_FORMAT_R8;
}

void zr_gpu_texture_size(const ZrGpuTexture *t, int *width, int *height) {
    if (width)
        *width = t->width;
    if (height)
        *height = t->height;
}

int zr_gpu_texture_format(const ZrGpuTexture *t) {
    return t ? t->format : ZR_GPU_FORMAT_RGBA8;
}

void zr_gpu_texture_write_alpha(ZrGpuDevice *d, ZrGpuTexture *t, int x, int y, int width, int height,
                                const void *pixels, int alpha_high) {
    WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    destination.texture = t->texture;
    destination.origin = {static_cast<uint32_t>(x), static_cast<uint32_t>(y), 0};
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = static_cast<uint32_t>(width) * 4;
    layout.rowsPerImage = static_cast<uint32_t>(height);
    WGPUExtent3D size = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
    const uint64_t bytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4;
    d->stats.texture_write_bytes += bytes;
    if (alpha_high >= 0) {
        t->alpha_high = std::max(t->alpha_high, std::min(alpha_high, 255));
    } else if (t->alpha_high < 255) {
        const uint8_t *texels = static_cast<const uint8_t *>(pixels);
        for (uint64_t i = 3; i < bytes && t->alpha_high < 255; i += 4)
            t->alpha_high = std::max<int>(t->alpha_high, texels[i]);
    }
    const uint64_t start = bytes >= ZR_GPU_TIMED_UPLOAD_BYTES ? timing_now_ns() : 0;
    wgpuQueueWriteTexture(d->queue, &destination, pixels, static_cast<size_t>(bytes), &layout, &size);
    d->pending_writes = true;
    if (start)
        count_timed_upload(bytes, start);
}

void zr_gpu_texture_write(ZrGpuDevice *d, ZrGpuTexture *t, int x, int y, int width, int height, const void *pixels) {
    zr_gpu_texture_write_alpha(d, t, x, y, width, height, pixels, -1);
}

void zr_gpu_texture_write_packed(ZrGpuDevice *d, ZrGpuTexture *t, int x, int y, int width, int height,
                                 const void *pixels) {
    if (!d || !t || !pixels || bc_block_bytes(t->format) != 0)
        return;
    const int pixel_bytes = zr_gpu_format_bytes(t->format);
    if (pixel_bytes <= 0 || t->format == ZR_GPU_FORMAT_DEPTH24_STENCIL8 || width <= 0 || height <= 0)
        return;
    WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    destination.texture = t->texture;
    destination.origin = {static_cast<uint32_t>(x), static_cast<uint32_t>(y), 0};
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = static_cast<uint32_t>(width * pixel_bytes);
    layout.rowsPerImage = static_cast<uint32_t>(height);
    WGPUExtent3D size = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
    const uint64_t bytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * pixel_bytes;
    d->stats.texture_write_bytes += bytes;
    wgpuQueueWriteTexture(d->queue, &destination, pixels, static_cast<size_t>(bytes), &layout, &size);
    d->pending_writes = true;
}

bool zr_gpu_has_bc7(ZrGpuDevice *d) {
    return d && d->bc7;
}

void zr_gpu_texture_write_blocks_level(ZrGpuDevice *d, ZrGpuTexture *t, int level, const void *blocks) {
    if (!d || !t || !blocks)
        return;
    const uint32_t block = bc_block_bytes(t->format);
    if (!block || level < 0 || level >= t->levels)
        return;
    const uint32_t lw = std::max(static_cast<uint32_t>(t->width) >> level, 1u);
    const uint32_t lh = std::max(static_cast<uint32_t>(t->height) >> level, 1u);
    const uint32_t bx = (lw + 3u) / 4u;
    const uint32_t by = (lh + 3u) / 4u;
    WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    destination.texture = t->texture;
    destination.mipLevel = static_cast<uint32_t>(level);
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = bx * block;
    layout.rowsPerImage = by;
    WGPUExtent3D size = {bx * 4u, by * 4u, 1u};
    const uint64_t bytes = static_cast<uint64_t>(bx) * by * block;
    d->stats.texture_write_bytes += bytes;
    t->alpha_high = t->alpha_norm ? 128 : 255;
    wgpuQueueWriteTexture(d->queue, &destination, blocks, static_cast<size_t>(bytes), &layout, &size);
    d->pending_writes = true;
}

void zr_gpu_texture_write_blocks(ZrGpuDevice *d, ZrGpuTexture *t, const void *blocks) {
    zr_gpu_texture_write_blocks_level(d, t, 0, blocks);
}

void zr_gpu_texture_write_level_alpha(ZrGpuDevice *d, ZrGpuTexture *t, int level, const void *pixels,
                                      int alpha_high) {
    if (!d || !t || !pixels || bc_block_bytes(t->format) != 0 || level < 0 || level >= t->levels)
        return;
    const int pixel_bytes = zr_gpu_format_bytes(t->format);
    if (pixel_bytes <= 0 || t->format == ZR_GPU_FORMAT_DEPTH24_STENCIL8)
        return;
    const uint32_t width = std::max(static_cast<uint32_t>(t->width) >> level, 1u);
    const uint32_t height = std::max(static_cast<uint32_t>(t->height) >> level, 1u);
    WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    destination.texture = t->texture;
    destination.mipLevel = static_cast<uint32_t>(level);
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = width * static_cast<uint32_t>(pixel_bytes);
    layout.rowsPerImage = height;
    WGPUExtent3D size = {width, height, 1};
    const uint64_t bytes = static_cast<uint64_t>(width) * height * static_cast<uint64_t>(pixel_bytes);
    d->stats.texture_write_bytes += bytes;
    /* The smaller levels hold no alpha above their level 0's (zr_texture_levels_generate). */
    if (t->format == ZR_GPU_FORMAT_RGBA8 && level == 0) {
        if (alpha_high >= 0) {
            t->alpha_high = std::max(t->alpha_high, std::min(alpha_high, 255));
        } else if (t->alpha_high < 255) {
            const uint8_t *texels = static_cast<const uint8_t *>(pixels);
            for (uint64_t i = 3; i < bytes && t->alpha_high < 255; i += 4)
                t->alpha_high = std::max<int>(t->alpha_high, texels[i]);
        }
    }
    wgpuQueueWriteTexture(d->queue, &destination, pixels, static_cast<size_t>(bytes), &layout, &size);
    d->pending_writes = true;
}

void zr_gpu_texture_write_level(ZrGpuDevice *d, ZrGpuTexture *t, int level, const void *pixels) {
    zr_gpu_texture_write_level_alpha(d, t, level, pixels, -1);
}

void zr_gpu_set_texture_level_bias(ZrGpuDevice *d, float bias) {
    if (d)
        d->texture_level_bias = std::isfinite(bias) ? std::clamp(bias, -4.0f, 4.0f) : 0.0f;
}

int zr_gpu_sampler_anisotropy(int anisotropy, int sampler) {
    if (anisotropy < 2 || !(sampler & ZR_SAMPLER_LINEAR) || (sampler & kSamplerMinOther))
        return 0;
    return anisotropy >= 16 ? 4 : anisotropy >= 8 ? 3 : anisotropy >= 4 ? 2 : 1;
}

float zr_gpu_texture_level(const ZrGpuTextureLevels *levels, float q) {
    if (!levels || levels->mode == ZR_GPU_LEVELS_NONE)
        return 0.0f;
    float level = levels->k;
    if (levels->scale != 0.0f) {
        const float scaled = q * (levels->q_scale > 0.0f ? levels->q_scale : 1.0f);
        level -= std::log2(std::fabs(scaled)) * levels->scale;
    }
    if (levels->mode == ZR_GPU_LEVELS_NEAREST)
        level = std::floor(level + 0.5f);
    return std::clamp(level, 0.0f, static_cast<float>(levels->max_level));
}

ZrGpuPipeline *zr_gpu_pipeline_get(ZrGpuDevice *d, const ZrGpuPipelineDesc *desc) {
    /* A pipeline with a second layer is made for the device's rule of whole levels. */
    const ZrGpuPipelineDesc keyed = normalize_pipeline_desc(d, *desc);
    uint64_t key = pipeline_key(keyed);
    auto it = d->pipelines.find(key);
    if (it != d->pipelines.end())
        return it->second;
    ZrGpuPipeline *p = create_pipeline(d, keyed);
    d->pipelines[key] = p;
    return p;
}

bool zr_gpu_second_layers_supported(ZrGpuDevice *d) {
    if (d->second_support != 0)
        return d->second_support > 0;
    d->second_support = -1;
    if (const char *env = std::getenv("ZOHAR_GPU_SECOND_LAYERS"); env && env[0] == '0') {
        zlog_write(log_channel(), ZLOG_INFO,
                   "second strips are drawn as draws of their own: ZOHAR_GPU_SECOND_LAYERS=0");
        return false;
    }
    /* Bands of opaque quads with a color per corner, each with an additive second strip at another
     * factor, drawn as two draws and as one draw with a second layer under each rule. */
    const int width = 64, height = 32;
    ZrGpuTexture *target = zr_gpu_texture_create(d, width, height, ZR_GPU_FORMAT_RGBA8,
                                                 ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_COPY_SOURCE);
    ZrGpuTexture *depth = zr_gpu_texture_create(d, width, height, ZR_GPU_FORMAT_DEPTH24_STENCIL8, ZR_GPU_USAGE_TARGET);
    if (!target || !depth) {
        zr_gpu_texture_destroy(d, target);
        zr_gpu_texture_destroy(d, depth);
        return false;
    }
    std::vector<ZrGpuVertex> first, second;
    const uint8_t fixes[4] = {128, 64, 255, 17};
    for (int band = 0; band < 4; band++) {
        const float x0 = band * 16.0f, x1 = x0 + 16.0f;
        const ZrGpuVertex a[4] = {{x0, 0, 7000, 1, 0, 0, 0, 40, 255, 128, 1},
                                  {x1, 0, 7000, 1, 1, 0, 255, 127, 63, 128, 1},
                                  {x0, float(height), 7000, 1, 0, 1, 31, 255, 200, 128, 1},
                                  {x1, float(height), 7000, 1, 1, 1, 180, 90, 5, 128, 1}};
        const ZrGpuVertex b[4] = {{x0, 0, 7000, 1, 0, 0, 255, 0, 30, 0, 1},
                                  {x1, 0, 7000, 1, 1, 0, 10, 200, 255, 160, 1},
                                  {x0, float(height), 7000, 1, 0, 1, 128, 64, 0, 255, 1},
                                  {x1, float(height), 7000, 1, 1, 1, 77, 255, 140, 96, 1}};
        for (int i : {0, 1, 2, 2, 1, 3}) {
            first.push_back(a[i]);
            second.push_back(b[i]);
        }
    }
    ZrGpuPipelineDesc first_desc = {};
    first_desc.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
    first_desc.has_depth = 1;
    first_desc.depth_test = ZR_DEPTH_GEQUAL;
    first_desc.depth_write = 1;
    ZrGpuPipelineDesc second_desc = first_desc;
    second_desc.depth_write = 0;
    second_desc.color_mask = ZR_COLOR_MASK_RGB;
    second_desc.blend_enable = 1;
    second_desc.blend_a = ZR_SEL_CS;
    second_desc.blend_b = ZR_SEL_ZERO;
    second_desc.blend_c = ZR_SEL_ONE;
    second_desc.blend_d = ZR_SEL_CD;
    ZrGpuPipelineDesc layered_desc = first_desc;
    layered_desc.second = 1;
    ZrGpuDrawParams params = {};
    params.tcc = 1;
    params.alpha_test = ZR_ATEST_ALWAYS;
    params.fix = 128;
    const ZrGpuClear clear = {true, true, true, 0.25f, 0.5f, 0.75f, 1.0f, 0, 0, false};
    std::vector<uint8_t> two(static_cast<size_t>(width) * height * 4), one(two.size());
    wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    zr_gpu_pass_begin(d, target, depth, &clear);
    for (int band = 0; band < 4; band++) {
        const uint32_t at = zr_gpu_vertices(d, first.data() + band * 6, 6);
        zr_gpu_draw(d, zr_gpu_pipeline_get(d, &first_desc), nullptr, 0, at, 6, &params);
        ZrGpuDrawParams add = params;
        add.premultiply = ZR_PREMULTIPLY_FIX;
        add.fix = fixes[band];
        const uint32_t at2 = zr_gpu_vertices(d, second.data() + band * 6, 6);
        zr_gpu_draw(d, zr_gpu_pipeline_get(d, &second_desc), nullptr, 0, at2, 6, &add);
    }
    zr_gpu_pass_end(d);
    bool read = zr_gpu_read(d, target, 0, 0, width, height, two.data()) == Z_OK;
    /* The rule that gives the two draws' picture, else the one nearest to it when no byte is more than
     * one level off and at most one in fifty is: a blend unit that works in less precision than
     * the shader follows no rule of the color alone (AMD's). */
    int rule = -1, nearest = -1;
    size_t nearest_bytes = two.size() / 50 + 1;
    for (int candidate = 0; candidate < LEVEL_RULES && read && rule < 0; candidate++) {
        d->level_rule = candidate;
        zr_gpu_pass_begin(d, target, depth, &clear);
        for (int band = 0; band < 4; band++) {
            ZrGpuDrawParams layered = params;
            layered.second.tcc = 1;
            layered.second.alpha_test = ZR_ATEST_ALWAYS;
            layered.second.premultiply = ZR_PREMULTIPLY_FIX;
            layered.second.fix = fixes[band];
            const uint32_t at = zr_gpu_vertices(d, first.data() + band * 6, 6);
            zr_gpu_second_vertices(d, at, second.data() + band * 6, 6);
            zr_gpu_draw(d, zr_gpu_pipeline_get(d, &layered_desc), nullptr, 0, at, 6, &layered);
        }
        zr_gpu_pass_end(d);
        read = zr_gpu_read(d, target, 0, 0, width, height, one.data()) == Z_OK;
        if (read && one == two)
            rule = candidate;
        if (read && rule < 0) {
            size_t bytes = 0;
            int most = 0;
            for (size_t i = 0; i < one.size(); i++) {
                const int by = std::abs(static_cast<int>(one[i]) - static_cast<int>(two[i]));
                bytes += by != 0;
                most = std::max(most, by);
            }
            zlog_write(log_channel(), ZLOG_DEBUG, "whole levels by rule %d: %zu of %zu bytes differ, by at most %d",
                       candidate, bytes, one.size(), most);
            if (most <= 1 && bytes < nearest_bytes) {
                nearest = candidate;
                nearest_bytes = bytes;
            }
        }
    }
    const bool exact = rule >= 0;
    if (!exact && read)
        rule = nearest;
    bool normal_ok = false;
    if (rule >= 0) {
        d->level_rule = rule;
        ZrGpuPipelineDesc normal_desc = first_desc;
        normal_desc.depth_write = 0;
        normal_desc.color_mask = ZR_COLOR_MASK_RGB;
        normal_desc.blend_enable = 1;
        normal_desc.blend_a = ZR_SEL_CS;
        normal_desc.blend_b = ZR_SEL_CD;
        normal_desc.blend_c = ZR_SEL_AS;
        normal_desc.blend_d = ZR_SEL_CD;
        zr_gpu_pass_begin(d, target, depth, &clear);
        for (int band = 0; band < 4; band++) {
            const uint32_t at = zr_gpu_vertices(d, first.data() + band * 6, 6);
            zr_gpu_draw(d, zr_gpu_pipeline_get(d, &first_desc), nullptr, 0, at, 6, &params);
            const uint32_t at2 = zr_gpu_vertices(d, second.data() + band * 6, 6);
            zr_gpu_draw(d, zr_gpu_pipeline_get(d, &normal_desc), nullptr, 0, at2, 6, &params);
        }
        zr_gpu_pass_end(d);
        read = zr_gpu_read(d, target, 0, 0, width, height, two.data()) == Z_OK;
        zr_gpu_pass_begin(d, target, depth, &clear);
        for (int band = 0; band < 4; band++) {
            ZrGpuDrawParams layered = params;
            layered.second.tcc = 1;
            layered.second.alpha_test = ZR_ATEST_ALWAYS;
            layered.second.blend = ZR_SECOND_BLEND_NORMAL;
            const uint32_t at = zr_gpu_vertices(d, first.data() + band * 6, 6);
            zr_gpu_second_vertices(d, at, second.data() + band * 6, 6);
            zr_gpu_draw(d, zr_gpu_pipeline_get(d, &layered_desc), nullptr, 0, at, 6, &layered);
        }
        zr_gpu_pass_end(d);
        read = read && zr_gpu_read(d, target, 0, 0, width, height, one.data()) == Z_OK;
        if (read) {
            int max_diff = 0;
            for (size_t i = 0; i < one.size(); i++)
                max_diff = std::max(max_diff, std::abs(static_cast<int>(one[i]) - static_cast<int>(two[i])));
            normal_ok = max_diff <= 1;
        }
    }
    /* ZOHAR_GPU_SECOND_LAYERS=2: as on a card that passes, whatever this one gave. For measuring a phone's work on
     * another computer, not for its picture. */
    const char *force = std::getenv("ZOHAR_GPU_SECOND_LAYERS");
    const bool forced = force && force[0] == '2';
    if (forced)
        rule = std::max(rule, 0);
    const bool passed = scope_passed(d) && (forced || (rule >= 0 && normal_ok));
    zr_gpu_texture_destroy(d, target);
    zr_gpu_texture_destroy(d, depth);
    d->level_rule = passed ? rule : 0;
    d->second_support = passed ? 1 : -1;
    d->second_exact = passed && exact;
    if (passed)
        zlog_write(log_channel(), ZLOG_INFO,
                   "second strips are drawn in the draw of their first strip (whole levels by rule %d%s)", rule,
                   exact ? "" : ", at most one level off in a few pixels");
    else
        zlog_write(log_channel(), ZLOG_WARN,
                   "second strips are drawn as draws of their own: no rule of whole levels gives the card's (%d)",
                   rule);
    return passed;
}

bool zr_gpu_second_layers_exact(ZrGpuDevice *d) {
    return zr_gpu_second_layers_supported(d) && d->second_exact;
}

int zr_gpu_pipeline_count(ZrGpuDevice *d) {
    return static_cast<int>(d->pipelines.size());
}

int zr_gpu_program_count(ZrGpuDevice *d) {
    return static_cast<int>(d->programs.size());
}

namespace {
ZrGpuPipeline *above_pipeline(ZrGpuDevice *d, ZrGpuPipeline *p, int k);
ZrGpuPipeline *zero_clamp_pipeline(ZrGpuDevice *d, ZrGpuPipeline *p);
} // namespace

int zr_gpu_warm_draw_programs(ZrGpuDevice *d, const ZrGpuWarmDesc *desc, bool (*between)(void *user), void *user) {
    if (!d || !desc)
        return 0;
    const auto start = std::chrono::steady_clock::now();
    /* What the device draws, asked first: a question not asked before builds pipelines of its
     * own, which are not counted here and get no call of between. */
    const bool lit = desc->lighting && zr_gpu_lighting_supported(d);
    const bool second = desc->second && zr_gpu_second_layers_supported(d);
    int sets[ZR_GPU_WARM_OUTPUT_SETS] = {};
    int set_count = 0;
    for (int k = 0; k < desc->output_set_count && k < ZR_GPU_WARM_OUTPUT_SETS; k++) {
        const int set = desc->output_sets[k] & (kOutputSets - 1);
        if (set != 0 && zr_gpu_outputs_supported(d, set))
            sets[set_count++] = set;
    }
    const int post_set = desc->post_output_set & (kOutputSets - 1);
    bool have_post_set = post_set != 0 && zr_gpu_outputs_supported(d, post_set);
    for (int k = 0; have_post_set && k < set_count; k++)
        if (sets[k] == post_set)
            have_post_set = false;
    const size_t programs_before = d->programs.size(), handles_before = d->handles.size();
    /* stopped: the callback said to stop; cut: that left a state unbuilt. */
    bool stopped = false, cut = false;
    auto go_on = [between, user, &stopped] {
        if (!stopped && between && !between(user))
            stopped = true;
        return !stopped;
    };
    go_on();
    /* A pipeline made ahead of any draw is made under the error scopes that the library offers
     * (it takes no scope for its internal errors, so a failure it reports as one is logged by the
     * device's handler here, as it would be at the draw, and the pipeline stays): a state that no
     * draw has tried on this device may fail to build. One that fails is forgotten, with its
     * program, its place in the device's maps and the modules and layouts made for it
     * (lazy_draw_forget), and the reason goes to the log without a warning, so that the draw that
     * needs it makes all of it again and gets the library's own error, as it would without the
     * warm-up. made is false for a pipeline that was there before, which is left as it is. */
    int failed = 0;
    std::string first_reason;
    auto guard = [d] {
        wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_OutOfMemory);
        wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    };
    auto stands = [d, &failed, &first_reason](ZrGpuPipeline *p, bool made, size_t programs, size_t handles,
                                              const LazyDraw &lazy) {
        std::string reason;
        const bool valid = scope_passed(d, &reason);
        const bool memory = scope_passed(d, &reason);
        if (valid && memory && p->pipeline)
            return true;
        if (!made)
            return false;
        if (d->handles.size() != handles) {
            auto handle = d->handles.find(pipeline_handle_key(p->desc, 0, p->discards));
            if (handle != d->handles.end()) {
                if (handle->second)
                    wgpuRenderPipelineRelease(handle->second);
                d->handles.erase(handle);
            }
        }
        const bool new_program = d->programs.size() != programs;
        d->programs.resize(programs);
        lazy_draw_forget(d, lazy);
        failed++;
        /* The library's reason comes as several indented lines; the log gets them as one, whole
         * at the debug level and cut short in the summary. */
        std::string line;
        for (char c : reason) {
            const bool space = c == ' ' || c == '\n' || c == '\r' || c == '\t';
            if (!(space && (line.empty() || line.back() == ' ')))
                line += space ? ' ' : c;
        }
        while (!line.empty() && line.back() == ' ')
            line.pop_back();
        if (line.empty())
            line = "no reason given";
        if (zlog_enabled(log_channel(), ZLOG_DEBUG)) {
            /* A new program had its line and its number from create_pipeline already; the number
             * goes to the next program. */
            const std::string which =
                new_program ? "draw program " + std::to_string(programs + 1) + " is forgotten, its pipeline"
                            : "a pipeline of a program built before";
            const char *kind = p->depth_only ? "depth only" : (p->lit ? "lit" : "not lit");
            zlog_write(log_channel(), ZLOG_DEBUG, "%s could not be built ahead of its draws (%s%s%s%s%s%s%s): %s",
                       which.c_str(), kind, p->second ? ", second layer" : "", p->desc.outputs ? ", extra outputs" : "",
                       p->occlude ? ", occlusion" : "", p->soft_particle ? ", soft particle" : "",
                       p->desc.dither ? ", dithered" : "", p->discards || p->depth_only ? "" : ", no discards",
                       line.c_str());
        }
        if (first_reason.empty()) {
            /* Cut between two characters of the library's UTF-8 text. */
            size_t end = std::min<size_t>(line.size(), 240);
            while (end > 0 && end < line.size() && (static_cast<unsigned char>(line[end]) & 0xC0) == 0x80)
                end--;
            first_reason = end < line.size() ? line.substr(0, end) + "..." : line;
        }
        return false;
    };
    /* A state and its copy without discards (taken by the draws whose pixels all pass), as a draw
     * would make them. The pipelines of the factors above 1.0 and the clamp of the subtracting
     * blends share the state's program. */
    auto warm = [d, &stopped, &cut, &go_on, &guard, &stands](const ZrGpuPipelineDesc &state) {
        if (stopped) {
            cut = true;
            return;
        }
        size_t programs = d->programs.size(), handles = d->handles.size();
        const size_t pipelines = d->pipelines.size();
        LazyDraw lazy = lazy_draw_objects(d);
        guard();
        ZrGpuPipeline *p = zr_gpu_pipeline_get(d, &state);
        const bool made = d->pipelines.size() != pipelines;
        if (!stands(p, made, programs, handles, lazy)) {
            if (made) {
                d->pipelines.erase(pipeline_key(p->desc));
                delete p;
                go_on();
            }
            return;
        }
        if (d->programs.size() != programs && !go_on())
            return;
        if (!p->kept_all && !p->depth_only && state.view == ZR_GPU_VIEW_NONE) {
            programs = d->programs.size();
            handles = d->handles.size();
            lazy = lazy_draw_objects(d);
            guard();
            ZrGpuPipeline *all = create_pipeline(d, p->desc, nullptr, 0, false);
            if (!stands(all, true, programs, handles, lazy)) {
                delete all;
                go_on();
                return;
            }
            p->kept_all = all;
            if (d->programs.size() != programs)
                go_on();
        }
    };
    struct WarmEntry {
        ZrGpuPipelineDesc state;
        bool extras_above = false;
    };
    std::vector<WarmEntry> entries;
    entries.reserve(160);
    auto enqueue = [&entries](const ZrGpuPipelineDesc &state, bool extras_above = false) {
        entries.push_back({state, extras_above});
    };
    auto enqueue_zprepass = [&enqueue, desc](const ZrGpuPipelineDesc &state) {
        if (desc->no_depth_first)
            return;
        ZrGpuPipelineDesc zpre = state;
        zpre.depth_test = ZR_DEPTH_EQUAL;
        zpre.depth_write = 0;
        enqueue(zpre);
    };
    ZrGpuPipelineDesc opaque = {};
    opaque.color_format = desc->color_format ? 1 : 0;
    opaque.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
    opaque.has_depth = 1;
    opaque.depth_test = ZR_DEPTH_GEQUAL;
    opaque.depth_write = 1;
    ZrGpuPipelineDesc blended = opaque;
    blended.depth_write = 0;
    blended.blend_enable = 1;
    blended.blend_a = ZR_SEL_CS;
    blended.blend_b = ZR_SEL_CD;
    blended.blend_c = ZR_SEL_AS;
    blended.blend_d = ZR_SEL_CD;
    for (int l = 0; l <= (lit ? 1 : 0); l++) {
        for (int s = 0; s <= (second ? 1 : 0); s++) {
            /* The surfaces of the scene, which write the extra outputs of their pass from their
             * vertices (dithered with the scene's dither), and the draws that write none. */
            ZrGpuPipelineDesc state = opaque;
            state.lighting = static_cast<uint8_t>(l);
            state.second = static_cast<uint8_t>(s);
            state.dither = desc->dither ? 1 : 0;
            /* Proven-opaque second-layer draws keep blend_enable = 1 with One/Zero blend. */
            ZrGpuPipelineDesc second_one_zero = state;
            second_one_zero.blend_enable = 1;
            second_one_zero.blend_a = ZR_SEL_CS;
            second_one_zero.blend_b = ZR_SEL_ZERO;
            second_one_zero.blend_c = ZR_SEL_ONE;
            second_one_zero.blend_d = ZR_SEL_ZERO;
            for (int k = 0; k < set_count; k++) {
                state.outputs = state.output_write = static_cast<uint8_t>(sets[k]);
                state.output_source = ZR_GPU_OUTPUT_VERTEX;
                enqueue(state);
                enqueue_zprepass(state);
                /* EP1 alpha-correction mask clear on lit/second-layer MRT surfaces. */
                if (l == 1 && s == 1) {
                    ZrGpuPipelineDesc mc = state;
                    mc.mask_write = ZR_MASK_WRITE_CLEAR;
                    enqueue(mc);
                    enqueue_zprepass(mc);
                }
                if (s == 1) {
                    second_one_zero.outputs = second_one_zero.output_write = static_cast<uint8_t>(sets[k]);
                    second_one_zero.output_source = ZR_GPU_OUTPUT_VERTEX;
                    enqueue(second_one_zero);
                }
                /* The pass's other draws that write the depth, which write zero to the outputs:
                 * those of the scene dithered as it is, the 2D ones never. */
                if (l == 0 && s == 0) {
                    state.output_source = ZR_GPU_OUTPUT_ZERO;
                    enqueue(state);
                    enqueue_zprepass(state);
                    if (state.dither) {
                        state.dither = 0;
                        enqueue(state);
                        enqueue_zprepass(state);
                        state.dither = 1;
                    }
                }
            }
            state.outputs = state.output_write = state.output_source = 0;
            enqueue(state);
            enqueue_zprepass(state);
            if (s == 1) {
                second_one_zero.outputs = second_one_zero.output_write = second_one_zero.output_source = 0;
                enqueue(second_one_zero);
            }
            if (state.dither) {
                state.dither = 0;
                enqueue(state);
                enqueue_zprepass(state);
                if (s == 1) {
                    second_one_zero.dither = 0;
                    enqueue(second_one_zero);
                }
            }
        }
        /* The translucent draws that read the ambient occlusion, which write no depth and so have
         * neither a second layer nor the dither. Warmed for main pass and MRT passes (sets + post_set),
         * both normal and fixed blend and RGBA/RGB masks. */
        if (desc->occlude) {
            const uint8_t occ_c[] = {ZR_SEL_AS, ZR_SEL_FIX};
            for (uint8_t c : occ_c) {
                ZrGpuPipelineDesc state = blended;
                state.lighting = static_cast<uint8_t>(l);
                state.blend_c = c;
                state.occlude = 1;
                enqueue(state, true);
                ZrGpuPipelineDesc rgb = state;
                rgb.color_mask = ZR_COLOR_MASK_RGB;
                enqueue(rgb, true);
                for (int k = 0; k < set_count; k++) {
                    ZrGpuPipelineDesc mo = state;
                    mo.outputs = static_cast<uint8_t>(sets[k]);
                    mo.output_write = 0;
                    mo.output_source = 0;
                    enqueue(mo, true);
                }
                if (have_post_set) {
                    ZrGpuPipelineDesc mo = state;
                    mo.outputs = static_cast<uint8_t>(post_set);
                    mo.output_write = 0;
                    mo.output_source = 0;
                    enqueue(mo, true);
                }
            }
        }
    }
    if (have_post_set) {
        for (int l = 0; l <= (lit ? 1 : 0); l++) {
            ZrGpuPipelineDesc state = opaque;
            state.lighting = static_cast<uint8_t>(l);
            state.dither = desc->dither ? 1 : 0;
            state.outputs = state.output_write = static_cast<uint8_t>(post_set);
            state.output_source = ZR_GPU_OUTPUT_VERTEX;
            enqueue(state);
            enqueue_zprepass(state);
            if (l == 0) {
                /* Style-2 alpha-group depth prepass with color_mask = NONE inside post-scene pass. */
                ZrGpuPipelineDesc dpre = state;
                dpre.color_mask = 0;
                enqueue(dpre);
                state.output_source = ZR_GPU_OUTPUT_ZERO;
                enqueue(state);
                enqueue_zprepass(state);
                if (state.dither) {
                    state.dither = 0;
                    enqueue(state);
                    enqueue_zprepass(state);
                }
            }
        }
    }
    /* Style-2 alpha-group depth prepass with color_mask = NONE inside MRT passes. */
    for (int k = 0; k < set_count; k++) {
        ZrGpuPipelineDesc dpre = opaque;
        dpre.color_mask = 0;
        dpre.dither = desc->dither ? 1 : 0;
        dpre.outputs = dpre.output_write = static_cast<uint8_t>(sets[k]);
        dpre.output_source = ZR_GPU_OUTPUT_VERTEX;
        enqueue(dpre);
    }
    if (desc->soft_particle) {
        /* want_soft in zr_frame.cpp only activates for normal alpha blend (CS, CD, AS, CD). */
        ZrGpuPipelineDesc state = blended;
        state.soft_particle = 1;
        enqueue(state, true);
        ZrGpuPipelineDesc gt = state;
        gt.depth_test = ZR_DEPTH_GREATER;
        enqueue(gt, true);
        ZrGpuPipelineDesc rgb = state;
        rgb.color_mask = ZR_COLOR_MASK_RGB;
        enqueue(rgb, true);
        rgb.depth_test = ZR_DEPTH_GREATER;
        enqueue(rgb, true);
    }
    /* The depth prepass. */
    ZrGpuPipelineDesc depth = {};
    depth.depth_only = 1;
    depth.has_depth = 1;
    depth.depth_test = ZR_DEPTH_GEQUAL;
    depth.depth_write = 1;
    enqueue(depth);
    /* Real battle/VFX/UI blend states emitted by kBlend in zr_frame.cpp, sharing the already-compiled
     * draw programs so translucent/additive/subtractive/special VFX, MRT blended draws, lines, mask
     * tests, and RGBA8 aux pages do not stall on runtime pipeline creation. */
    {
        /* Primary blends: normal, add (premultiplied), subtract (premultiplied + RGBA16F zero_clamp), fixed. */
        const uint8_t core_blends[][4] = {
            {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_CD},    /* ZR_BLEND_NORMAL */
            {ZR_SEL_CS, ZR_SEL_ZERO, ZR_SEL_ONE, ZR_SEL_CD}, /* ZR_BLEND_ADD / FIXED_ADD */
            {ZR_SEL_ZERO, ZR_SEL_CS, ZR_SEL_ONE, ZR_SEL_CD}, /* ZR_BLEND_SUBTRACT / FIXED_SUBTRACT */
            {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_FIX, ZR_SEL_CD},   /* ZR_BLEND_FIXED */
        };
        /* Special X1/X2/X3 VFX blends: dest alpha, difference, darken, darken fixed, darken fixed add. */
        const uint8_t special_blends[][4] = {
            {ZR_SEL_CD, ZR_SEL_CS, ZR_SEL_AD, ZR_SEL_CS},      /* ZR_BLEND_DEST_ALPHA */
            {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_ZERO},    /* ZR_BLEND_DIFFERENCE */
            {ZR_SEL_CD, ZR_SEL_ZERO, ZR_SEL_AS, ZR_SEL_ZERO},  /* ZR_BLEND_DARKEN */
            {ZR_SEL_CD, ZR_SEL_ZERO, ZR_SEL_FIX, ZR_SEL_ZERO}, /* ZR_BLEND_DARKEN_FIXED */
            {ZR_SEL_CD, ZR_SEL_ZERO, ZR_SEL_FIX, ZR_SEL_CS},   /* ZR_BLEND_DARKEN_FIXED_ADD */
        };
        int all_sets[ZR_GPU_WARM_OUTPUT_SETS + 1] = {};
        int all_set_count = 0;
        for (int k = 0; k < set_count; k++)
            all_sets[all_set_count++] = sets[k];
        if (have_post_set)
            all_sets[all_set_count++] = post_set;
        for (size_t b = 0; b < sizeof(core_blends) / sizeof(core_blends[0]); b++) {
            ZrGpuPipelineDesc state = blended;
            state.blend_a = core_blends[b][0];
            state.blend_b = core_blends[b][1];
            state.blend_c = core_blends[b][2];
            state.blend_d = core_blends[b][3];
            enqueue(state, true);
            /* VFX draws with depth_test GREATER and depth_write 0. */
            ZrGpuPipelineDesc gt = state;
            gt.depth_test = ZR_DEPTH_GREATER;
            enqueue(gt, true);
            /* 2D/UI & fullscreen effect draws with depth_test ALWAYS and depth_write 0. */
            ZrGpuPipelineDesc always = state;
            always.depth_test = ZR_DEPTH_ALWAYS;
            enqueue(always, true);
            /* RGB-only color mask (alpha write masked off), both GEQUAL and ALWAYS. */
            ZrGpuPipelineDesc rgb = state;
            rgb.color_mask = ZR_COLOR_MASK_RGB;
            enqueue(rgb, true);
            ZrGpuPipelineDesc rgb_always = rgb;
            rgb_always.depth_test = ZR_DEPTH_ALWAYS;
            enqueue(rgb_always, true);
            /* Depth-writing blended draws (alpha-tested cutouts / break-up pieces / overlays). */
            if (b == 0 || b == 1 || b == 3) {
                ZrGpuPipelineDesc dw_always = always;
                dw_always.depth_write = 1;
                enqueue(dw_always, true);
                if (desc->dither) {
                    ZrGpuPipelineDesc dw_dith = state;
                    dw_dith.depth_write = 1;
                    dw_dith.dither = 1;
                    enqueue(dw_dith, true);
                    if (lit && b == 0) {
                        dw_dith.lighting = 1;
                        enqueue(dw_dith, true);
                    }
                }
            }
            /* Second-layer normal & additive blends (EP3 battle/VFX). */
            if (second && b < 2) {
                ZrGpuPipelineDesc sbl = state;
                sbl.second = 1;
                enqueue(sbl, true);
            }
            /* Lit normal & additive blends. */
            if (lit && b < 2) {
                ZrGpuPipelineDesc lstate = state;
                lstate.lighting = 1;
                enqueue(lstate, true);
                ZrGpuPipelineDesc lrgb = lstate;
                lrgb.color_mask = ZR_COLOR_MASK_RGB;
                enqueue(lrgb, true);
            }
            /* Blended in-pass draws inside MRT passes (sets + post_set; outputs != 0, output_write = 0). */
            for (int k = 0; k < all_set_count; k++) {
                ZrGpuPipelineDesc mrt_b = state;
                mrt_b.outputs = static_cast<uint8_t>(all_sets[k]);
                mrt_b.output_write = 0;
                mrt_b.output_source = 0;
                enqueue(mrt_b, true);
                ZrGpuPipelineDesc mrt_rgb = mrt_b;
                mrt_rgb.color_mask = ZR_COLOR_MASK_RGB;
                enqueue(mrt_rgb, true);
                if (lit && b < 2) {
                    ZrGpuPipelineDesc mrt_lit = mrt_b;
                    mrt_lit.lighting = 1;
                    enqueue(mrt_lit, true);
                    ZrGpuPipelineDesc mrt_lit_rgb = mrt_lit;
                    mrt_lit_rgb.color_mask = ZR_COLOR_MASK_RGB;
                    enqueue(mrt_lit_rgb, true);
                }
            }
        }
        for (size_t b = 0; b < sizeof(special_blends) / sizeof(special_blends[0]); b++) {
            ZrGpuPipelineDesc state = blended;
            state.blend_a = special_blends[b][0];
            state.blend_b = special_blends[b][1];
            state.blend_c = special_blends[b][2];
            state.blend_d = special_blends[b][3];
            enqueue(state, true);
            state.depth_test = ZR_DEPTH_ALWAYS;
            enqueue(state, true);
            if (b >= 3) {
                state.depth_write = 1;
                enqueue(state, true);
            }
        }
        /* Line topology (opaque, normal blend, additive). */
        {
            ZrGpuPipelineDesc line_op = opaque;
            line_op.topology = ZR_TOPOLOGY_LINES;
            enqueue(line_op);
            line_op.depth_write = 0;
            line_op.depth_test = ZR_DEPTH_ALWAYS;
            enqueue(line_op);
            ZrGpuPipelineDesc line_bl = blended;
            line_bl.topology = ZR_TOPOLOGY_LINES;
            enqueue(line_bl);
            line_bl.blend_b = ZR_SEL_ZERO;
            line_bl.blend_c = ZR_SEL_ONE;
            enqueue(line_bl);
        }
        /* Opaque color_mask = NONE / ALPHA / RGB-only, depth-test GREATER/ALWAYS, and mask states. */
        {
            ZrGpuPipelineDesc none_op = opaque;
            none_op.color_mask = 0;
            enqueue(none_op);
            none_op.depth_test = ZR_DEPTH_ALWAYS;
            enqueue(none_op);

            /* EP1 alpha-channel-only mask/transition quads (color_mask = ALPHA). */
            ZrGpuPipelineDesc alpha_op = opaque;
            alpha_op.color_mask = ZR_COLOR_MASK_ALPHA;
            alpha_op.depth_write = 0;
            alpha_op.depth_test = ZR_DEPTH_ALWAYS;
            alpha_op.mask_write = ZR_MASK_WRITE_SET;
            enqueue(alpha_op);
            alpha_op.depth_test = ZR_DEPTH_GREATER;
            alpha_op.mask_write = ZR_MASK_WRITE_CLEAR;
            enqueue(alpha_op);

            /* Opaque depth_test GREATER with depth_write 0 (EP1 decals/overlays, main + MRT). */
            ZrGpuPipelineDesc gt_op = opaque;
            gt_op.depth_test = ZR_DEPTH_GREATER;
            gt_op.depth_write = 0;
            enqueue(gt_op);
            for (int k = 0; k < set_count; k++) {
                ZrGpuPipelineDesc mrt_gt = gt_op;
                mrt_gt.outputs = static_cast<uint8_t>(sets[k]);
                mrt_gt.output_write = 0;
                mrt_gt.output_source = 0;
                enqueue(mrt_gt);
            }

            ZrGpuPipelineDesc rgb_op = opaque;
            rgb_op.color_mask = ZR_COLOR_MASK_RGB;
            enqueue(rgb_op);
            rgb_op.depth_write = 0;
            rgb_op.depth_test = ZR_DEPTH_GREATER;
            enqueue(rgb_op);
            rgb_op.depth_test = ZR_DEPTH_ALWAYS;
            enqueue(rgb_op);
            for (uint8_t mt : {static_cast<uint8_t>(ZR_MASK_TEST_SET), static_cast<uint8_t>(ZR_MASK_TEST_CLEAR)}) {
                ZrGpuPipelineDesc mop = opaque;
                mop.mask_test = mt;
                enqueue(mop);
                mop.depth_test = ZR_DEPTH_ALWAYS;
                mop.depth_write = 0;
                enqueue(mop);
                ZrGpuPipelineDesc mbl = blended;
                mbl.mask_test = mt;
                enqueue(mbl);
                mbl.depth_test = ZR_DEPTH_ALWAYS;
                enqueue(mbl);
            }
        }
        /* What the battles and places of Episode I draw beyond all these, from the log of the states made while the game
         * runs (create_pipeline) in 33 of them. On a computer such a state takes a moment. A phone's driver took three
         * seconds in the middle of a fight, the first time, for the lit surfaces that mark the picture beside contact
         * shadows. */
        if (zr_phone_ways()) {
            for (int l = 0; l <= (lit ? 1 : 0); l++)
                for (int s = 0; s <= (second ? 1 : 0); s++)
                    for (int k = 0; k < set_count; k++) {
                        ZrGpuPipelineDesc state = opaque;
                        state.lighting = static_cast<uint8_t>(l);
                        state.second = static_cast<uint8_t>(s);
                        state.mask_write = ZR_MASK_WRITE_SET;
                        state.outputs = state.output_write = static_cast<uint8_t>(sets[k]);
                        state.output_source = ZR_GPU_OUTPUT_VERTEX;
                        enqueue(state);
                    }
            const uint8_t none = 0xFF, keep = ZR_MASK_WRITE_KEEP, all = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
            /* The blend's four lanes (none in the first: no blend), the depth test and write, the mask's write, the color
             * lanes, and whether the state is also drawn where the pass has extra outputs, which it leaves alone. */
            const struct {
                uint8_t a, b, c, d, test, write, mask, color;
                bool outputs;
            } more[] = {
                {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_FIX, ZR_SEL_CD, ZR_DEPTH_ALWAYS, 0, keep, ZR_COLOR_MASK_RGB, true},
                {none, 0, 0, 0, ZR_DEPTH_ALWAYS, 0, ZR_MASK_WRITE_CLEAR, ZR_COLOR_MASK_ALPHA, true},
                {none, 0, 0, 0, ZR_DEPTH_ALWAYS, 0, keep, ZR_COLOR_MASK_ALPHA, false},
                {none, 0, 0, 0, ZR_DEPTH_GREATER, 0, keep, all, true},
                {none, 0, 0, 0, ZR_DEPTH_GREATER, 0, keep, ZR_COLOR_MASK_RGB, true},
                {none, 0, 0, 0, ZR_DEPTH_GREATER, 0, ZR_MASK_WRITE_SET, ZR_COLOR_MASK_ALPHA, false},
                {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_CD, ZR_DEPTH_ALWAYS, 0, keep, all, true},
                {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_CD, ZR_DEPTH_ALWAYS, 0, ZR_MASK_WRITE_CLEAR, all, false},
                {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_CD, ZR_DEPTH_GREATER, 1, keep, all, false},
                {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_CD, ZR_DEPTH_GREATER, 1, ZR_MASK_WRITE_CLEAR, all, false},
                {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_CD, ZR_DEPTH_GEQUAL, 1, ZR_MASK_WRITE_SET, all, false},
                {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_CD, ZR_DEPTH_GEQUAL, 1, keep, all, false},
                {ZR_SEL_CS, ZR_SEL_CD, ZR_SEL_AS, ZR_SEL_CD, ZR_DEPTH_ALWAYS, 1, keep, all, false},
                {ZR_SEL_CS, ZR_SEL_ZERO, ZR_SEL_ONE, ZR_SEL_CD, ZR_DEPTH_GEQUAL, 1, keep, all, false},
                {ZR_SEL_CS, ZR_SEL_ZERO, ZR_SEL_ONE, ZR_SEL_CD, ZR_DEPTH_ALWAYS, 1, keep, all, false},
                {ZR_SEL_CD, ZR_SEL_ZERO, ZR_SEL_FIX, ZR_SEL_CS, ZR_DEPTH_ALWAYS, 1, keep, all, false},
                {none, 0, 0, 0, ZR_DEPTH_ALWAYS, 1, keep, all, false},
            };
            for (const auto &m : more) {
                ZrGpuPipelineDesc state = opaque;
                state.blend_enable = m.a != none ? 1 : 0;
                state.blend_a = m.a != none ? m.a : 0;
                state.blend_b = m.b;
                state.blend_c = m.c;
                state.blend_d = m.d;
                state.depth_test = m.test;
                state.depth_write = m.write;
                state.mask_write = m.mask;
                state.color_mask = m.color;
                enqueue(state);
                for (int k = 0; m.outputs && k < set_count; k++) {
                    state.outputs = static_cast<uint8_t>(sets[k]);
                    enqueue(state);
                }
            }
            if (desc->occlude)
                for (int l = 0; l <= (lit ? 1 : 0); l++) {
                    ZrGpuPipelineDesc state = blended;
                    state.blend_c = ZR_SEL_FIX;
                    state.lighting = static_cast<uint8_t>(l);
                    state.occlude = 1;
                    enqueue(state);
                }
            /* The picture brought from one size to another, as when video.steady_60 changes the resolution. */
            for (uint8_t format = 0; format <= opaque.color_format; format++) {
                ZrGpuPipelineDesc state = {};
                state.color_mask = all;
                state.color_format = format;
                enqueue(state);
            }
        }
        /* RGBA8 aux/page targets (glow capture pages, transitions, portraits) when game target is RGBA16F. */
        if (desc->color_format) {
            ZrGpuPipelineDesc aux_opaque = opaque;
            aux_opaque.color_format = 0;
            enqueue(aux_opaque);
            ZrGpuPipelineDesc aux_none = aux_opaque;
            aux_none.color_mask = 0;
            enqueue(aux_none);
            if (lit) {
                ZrGpuPipelineDesc aux_lit = aux_opaque;
                aux_lit.lighting = 1;
                enqueue(aux_lit);
            }
            aux_opaque.depth_test = ZR_DEPTH_ALWAYS;
            aux_opaque.depth_write = 0;
            enqueue(aux_opaque);
            ZrGpuPipelineDesc aux_rgb = aux_opaque;
            aux_rgb.color_mask = ZR_COLOR_MASK_RGB;
            enqueue(aux_rgb);
            aux_opaque.mask_write = ZR_MASK_WRITE_SET;
            enqueue(aux_opaque);
            for (size_t b = 0; b < sizeof(core_blends) / sizeof(core_blends[0]); b++) {
                ZrGpuPipelineDesc aux_blend = blended;
                aux_blend.color_format = 0;
                aux_blend.blend_a = core_blends[b][0];
                aux_blend.blend_b = core_blends[b][1];
                aux_blend.blend_c = core_blends[b][2];
                aux_blend.blend_d = core_blends[b][3];
                enqueue(aux_blend, true);
                if (b == 0) {
                    ZrGpuPipelineDesc aux_gt = aux_blend;
                    aux_gt.depth_test = ZR_DEPTH_GREATER;
                    enqueue(aux_gt, true);
                    ZrGpuPipelineDesc aux_dw = aux_blend;
                    aux_dw.color_mask = ZR_COLOR_MASK_RGB;
                    aux_dw.depth_write = 1;
                    enqueue(aux_dw, true);
                    if (lit) {
                        ZrGpuPipelineDesc aux_lit_b = aux_blend;
                        aux_lit_b.lighting = 1;
                        enqueue(aux_lit_b, true);
                    }
                }
                if (second && b < 2) {
                    ZrGpuPipelineDesc aux_sec = aux_blend;
                    aux_sec.second = 1;
                    enqueue(aux_sec, true);
                }
                aux_blend.depth_test = ZR_DEPTH_ALWAYS;
                enqueue(aux_blend, true);
            }
        }
        /* 2D/UI states for U.M.N. / Mail / Interface (tya_uml, xgl_font, umn_interface2, end_print):
         * opaque with depth_test ALWAYS/GREATER/GEQUAL + mask_write CLEAR/SET, and normal alpha blend
         * with depth_test GEQUAL/GREATER + depth_write 1 + mask_write KEEP/SET. */
        {
            ZrGpuPipelineDesc ui_opaque = opaque;
            ui_opaque.depth_test = ZR_DEPTH_ALWAYS;
            enqueue(ui_opaque);
            ui_opaque.depth_write = 0;
            enqueue(ui_opaque);
            ui_opaque.mask_write = ZR_MASK_WRITE_CLEAR;
            enqueue(ui_opaque);
            ui_opaque.mask_write = ZR_MASK_WRITE_SET;
            enqueue(ui_opaque);
            if (desc->dither) {
                ui_opaque.depth_write = 1;
                ui_opaque.dither = 1;
                enqueue(ui_opaque);
            }
            ui_opaque = opaque;
            ui_opaque.mask_write = ZR_MASK_WRITE_SET;
            enqueue(ui_opaque);
            ui_opaque.depth_test = ZR_DEPTH_GREATER;
            enqueue(ui_opaque);

            ZrGpuPipelineDesc ui_blend = blended;
            ui_blend.depth_test = ZR_DEPTH_GEQUAL;
            ui_blend.depth_write = 1;
            ui_blend.mask_write = ZR_MASK_WRITE_KEEP;
            enqueue(ui_blend);
            ui_blend.depth_test = ZR_DEPTH_GREATER;
            enqueue(ui_blend);
            ui_blend.depth_test = ZR_DEPTH_GEQUAL;
            ui_blend.mask_write = ZR_MASK_WRITE_SET;
            enqueue(ui_blend);
            ui_blend.depth_test = ZR_DEPTH_GREATER;
            enqueue(ui_blend);
        }
    }
    unsigned warm_threads = 0;
    if (const char *env = std::getenv("ZOHAR_GPU_WARM_THREADS")) {
        char *end = nullptr;
        const long val = std::strtol(env, &end, 10);
        if (end != env && *end == '\0' && val >= 0)
            warm_threads = static_cast<unsigned>(std::clamp<long>(val, 1, 16));
    }
    if (warm_threads == 0) {
        const unsigned hw = std::thread::hardware_concurrency();
        warm_threads = hw <= 1 ? 1u : std::clamp(hw, 1u, 6u);
    }
    auto warm_blend_extras = [d, &stopped, &cut, &guard, &stands](const ZrGpuPipelineDesc &state, bool above) {
        if (stopped) {
            cut = true;
            return;
        }
        auto it = d->pipelines.find(pipeline_key(normalize_pipeline_desc(d, state)));
        if (it == d->pipelines.end())
            return;
        ZrGpuPipeline *targets[2] = {it->second, it->second->kept_all};
        for (ZrGpuPipeline *p : targets) {
            if (!p)
                continue;
            if (above && p->above_plan.count > 0) {
                for (int k = 0; k < p->above_plan.count; k++) {
                    if (p->above[k])
                        continue;
                    const size_t programs = d->programs.size(), handles = d->handles.size();
                    LazyDraw lazy = lazy_draw_objects(d);
                    guard();
                    ZrGpuPipeline *ap = above_pipeline(d, p, k);
                    if (!stands(ap, true, programs, handles, lazy)) {
                        delete ap;
                        p->above[k] = nullptr;
                    }
                }
            }
            if (p->needs_zero_clamp && !p->zero_clamp) {
                const size_t programs = d->programs.size(), handles = d->handles.size();
                LazyDraw lazy = lazy_draw_objects(d);
                guard();
                ZrGpuPipeline *zp = zero_clamp_pipeline(d, p);
                if (!stands(zp, true, programs, handles, lazy)) {
                    delete zp;
                    p->zero_clamp = nullptr;
                }
            }
        }
    };
    unsigned used_threads = 1;
    if (stopped) {
        if (!entries.empty())
            cut = true;
    } else if (warm_threads <= 1) {
        for (const WarmEntry &entry : entries) {
            warm(entry.state);
            if (entry.extras_above)
                warm_blend_extras(entry.state, true);
        }
    } else {
        /* Compile in waves of bounded size when a progress callback is provided so between()
         * (which may present an overlay or resize the surface on the same device) only ever runs
         * with no worker threads active and no error scopes open. */
        struct JobSpec {
            ZrGpuPipelineDesc desc = {};
            AboveDraw above = {};
            bool has_above = false;
            int part = 0;
            bool discards = true;
            bool plain = false;
            uint64_t key = 0;
        };
        struct ParallelJob {
            PreparedDrawPipeline prep;
            WGPURenderPipeline handle = nullptr;
        };
        const size_t wave_job_target = between ? static_cast<size_t>(warm_threads) * 2u : SIZE_MAX;
        size_t entry_idx = 0;
        while (entry_idx < entries.size()) {
            if (stopped) {
                cut = true;
                break;
            }
            const size_t wave_start = entry_idx;
            std::vector<JobSpec> specs;
            std::unordered_map<uint64_t, size_t> job_by_key;
            auto queue_spec = [&](const ZrGpuPipelineDesc &jdesc, const AboveDraw *above, int part, bool discards,
                                  bool plain = false) {
                const bool eff_discards = !jdesc.depth_only && (discards || jdesc.view != ZR_GPU_VIEW_NONE);
                const uint64_t key = pipeline_handle_key(jdesc, part, eff_discards, plain);
                if (d->handles.find(key) != d->handles.end() || job_by_key.find(key) != job_by_key.end())
                    return;
                job_by_key.emplace(key, specs.size());
                JobSpec spec;
                spec.desc = jdesc;
                if (above) {
                    spec.above = *above;
                    spec.has_above = true;
                }
                spec.part = part;
                spec.discards = discards;
                spec.plain = plain;
                spec.key = key;
                specs.push_back(spec);
            };
            while (entry_idx < entries.size() && (specs.size() < wave_job_target || entry_idx == wave_start)) {
                const WarmEntry &entry = entries[entry_idx++];
                const ZrGpuPipelineDesc keyed = normalize_pipeline_desc(d, entry.state);
                queue_spec(keyed, nullptr, 0, true);
                if (!keyed.depth_only && keyed.view == ZR_GPU_VIEW_NONE)
                    queue_spec(keyed, nullptr, 0, false);
                if (plain_state(keyed))
                    queue_spec(keyed, nullptr, 0, false, true);
                if (entry.extras_above && !keyed.depth_only) {
                    const AbovePlan plan = above_plan(keyed);
                    for (int k = 0; k < plan.count; k++) {
                        const ZrGpuPipelineDesc adesc = above_part_desc(keyed, plan, k);
                        queue_spec(adesc, &plan.draws[k], k + 1, true);
                        if (keyed.view == ZR_GPU_VIEW_NONE)
                            queue_spec(adesc, &plan.draws[k], k + 1, false);
                    }
                    if (keyed.color_format != 0 && keyed.blend_enable && (keyed.color_mask & ZR_COLOR_MASK_RGB) != 0) {
                        WGPUBlendState bs = {};
                        map_blend(keyed, &bs);
                        if (bs.color.operation == WGPUBlendOperation_ReverseSubtract ||
                            bs.color.operation == WGPUBlendOperation_Subtract) {
                            const ZrGpuPipelineDesc zdesc = zero_clamp_desc(keyed);
                            const AboveDraw clamp_op = zero_clamp_above_op();
                            queue_spec(zdesc, &clamp_op, 3, true);
                            if (keyed.view == ZR_GPU_VIEW_NONE)
                                queue_spec(zdesc, &clamp_op, 3, false);
                        }
                    }
                }
            }
            const size_t wave_end = entry_idx;
            if (specs.size() < 2) {
                for (size_t i = wave_start; i < wave_end; i++) {
                    warm(entries[i].state);
                    if (entries[i].extras_above)
                        warm_blend_extras(entries[i].state, true);
                }
                continue;
            }

            const LazyDraw lazy_before = lazy_draw_objects(d);
            guard();
            std::vector<ParallelJob> jobs(specs.size());
            for (size_t i = 0; i < specs.size(); i++) {
                const JobSpec &spec = specs[i];
                prepare_draw_pipeline(d, spec.desc, spec.has_above ? &spec.above : nullptr, spec.part, spec.discards,
                                      spec.plain, jobs[i].prep, nullptr);
                ZDBG_ASSERT(jobs[i].prep.key == spec.key);
            }

            std::fenv_t caller_fenv;
            std::fegetenv(&caller_fenv);
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
            const unsigned int caller_mxcsr = _mm_getcsr();
#endif
            std::atomic<size_t> next_job{0};
            const unsigned worker_count = static_cast<unsigned>(std::min<size_t>(warm_threads, jobs.size()));
            std::vector<std::thread> workers;
            workers.reserve(worker_count);
            for (unsigned t = 0; t < worker_count; t++) {
                workers.emplace_back([&] {
                    std::fesetenv(&caller_fenv);
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
                    _mm_setcsr(caller_mxcsr);
#endif
                    for (;;) {
                        const size_t idx = next_job.fetch_add(1, std::memory_order_relaxed);
                        if (idx >= jobs.size())
                            break;
                        jobs[idx].handle = build_render_pipeline_handle(d->device, jobs[idx].prep);
                    }
                });
            }
            for (std::thread &w : workers)
                w.join();

            const bool valid = scope_passed(d);
            const bool memory = scope_passed(d);
            bool all_ok = valid && memory;
            for (const ParallelJob &job : jobs)
                if (!job.handle)
                    all_ok = false;

            if (!all_ok) {
                for (ParallelJob &job : jobs) {
                    if (job.handle) {
                        wgpuRenderPipelineRelease(job.handle);
                        job.handle = nullptr;
                    }
                }
                lazy_draw_forget(d, lazy_before);
                for (size_t i = wave_start; i < wave_end; i++) {
                    warm(entries[i].state);
                    if (entries[i].extras_above)
                        warm_blend_extras(entries[i].state, true);
                }
                continue;
            }

            used_threads = std::max(used_threads, worker_count);
            auto commit_handle = [&](uint64_t key) {
                if (d->handles.find(key) != d->handles.end())
                    return;
                auto jit = job_by_key.find(key);
                if (jit == job_by_key.end())
                    return;
                ParallelJob &job = jobs[jit->second];
                if (job.handle) {
                    d->handles[key] = job.handle;
                    job.handle = nullptr;
                }
            };
            for (size_t i = wave_start; i < wave_end; i++) {
                const WarmEntry &entry = entries[i];
                if (stopped) {
                    cut = true;
                    break;
                }
                const ZrGpuPipelineDesc keyed = normalize_pipeline_desc(d, entry.state);
                commit_handle(pipeline_handle_key(keyed, 0, !keyed.depth_only));
                size_t programs = d->programs.size();
                ZrGpuPipeline *p = zr_gpu_pipeline_get(d, &entry.state);
                if (d->programs.size() != programs && !go_on()) {
                    if (entry.extras_above) {
                        cut = true;
                        break;
                    }
                    continue;
                }
                if (!p->kept_all && !p->depth_only && entry.state.view == ZR_GPU_VIEW_NONE) {
                    commit_handle(pipeline_handle_key(p->desc, 0, false));
                    programs = d->programs.size();
                    p->kept_all = create_pipeline(d, p->desc, nullptr, 0, false);
                    if (d->programs.size() != programs && !go_on()) {
                        if (entry.extras_above) {
                            cut = true;
                            break;
                        }
                        continue;
                    }
                }
                if (!p->plain && plain_state(p->desc)) {
                    commit_handle(pipeline_handle_key(p->desc, 0, false, true));
                    programs = d->programs.size();
                    p->plain = create_pipeline(d, p->desc, nullptr, 0, false, true);
                    if (d->programs.size() != programs && !go_on()) {
                        cut = true;
                        break;
                    }
                }
                if (entry.extras_above) {
                    if (stopped) {
                        cut = true;
                        break;
                    }
                    ZrGpuPipeline *targets[2] = {p, p->kept_all};
                    for (ZrGpuPipeline *tp : targets) {
                        if (!tp)
                            continue;
                        if (tp->above_plan.count > 0) {
                            for (int k = 0; k < tp->above_plan.count; k++) {
                                if (tp->above[k])
                                    continue;
                                const ZrGpuPipelineDesc adesc = above_part_desc(tp->desc, tp->above_plan, k);
                                commit_handle(pipeline_handle_key(adesc, k + 1, !adesc.depth_only && tp->discards));
                                above_pipeline(d, tp, k);
                            }
                        }
                        if (tp->needs_zero_clamp && !tp->zero_clamp) {
                            const ZrGpuPipelineDesc zdesc = zero_clamp_desc(tp->desc);
                            commit_handle(pipeline_handle_key(zdesc, 3, !zdesc.depth_only && tp->discards));
                            zero_clamp_pipeline(d, tp);
                        }
                    }
                }
            }
            for (ParallelJob &job : jobs) {
                if (job.handle) {
                    wgpuRenderPipelineRelease(job.handle);
                    job.handle = nullptr;
                }
            }
        }
    }
    const int built = static_cast<int>(d->programs.size() - programs_before);
    if (built > 0 || failed > 0 || cut) {
        const size_t pipelines = d->handles.size() - handles_before;
        std::string left;
        if (failed == 1)
            left = ", 1 pipeline could not be built and is left to its draw (" + first_reason + ")";
        else if (failed > 1)
            left = ", " + std::to_string(failed) +
                   " pipelines could not be built and are left to their draws (the first: " + first_reason + ")";
        std::string threads_note = used_threads > 1 ? ", " + std::to_string(used_threads) + " threads" : "";
        zlog_write(log_channel(), ZLOG_INFO, "draw programs built ahead of the draws: %d %s in %zu %s, %.0f ms%s%s%s",
                   built, built == 1 ? "program" : "programs", pipelines, pipelines == 1 ? "pipeline" : "pipelines",
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(),
                   threads_note.c_str(), left.c_str(), cut ? ", stopped by the caller" : "");
#ifdef _WIN32
        log_dxc_cache_stats(d);
#endif
#ifdef __ANDROID__
        zr_vk_cache::save_soon(false);
#endif
    }
    return built;
}

int zr_gpu_warm_draw_program_count(ZrGpuDevice *d, const ZrGpuWarmDesc *desc) {
    if (!d || !desc)
        return 0;
    const bool lit = desc->lighting && zr_gpu_lighting_supported(d);
    const bool second = desc->second && zr_gpu_second_layers_supported(d);
    int sets[ZR_GPU_WARM_OUTPUT_SETS] = {};
    int set_count = 0;
    for (int k = 0; k < desc->output_set_count && k < ZR_GPU_WARM_OUTPUT_SETS; k++) {
        const int set = desc->output_sets[k] & (kOutputSets - 1);
        if (set != 0 && zr_gpu_outputs_supported(d, set))
            sets[set_count++] = set;
    }
    const int post_set = desc->post_output_set & (kOutputSets - 1);
    bool have_post_set = post_set != 0 && zr_gpu_outputs_supported(d, post_set);
    for (int k = 0; have_post_set && k < set_count; k++)
        if (sets[k] == post_set)
            have_post_set = false;
    const int lit_n = lit ? 2 : 1;
    const int sec_n = second ? 2 : 1;
    const int dither_n = desc->dither ? 2 : 1;
    int states = 0;
    /* Main (lit x second) loop: each output set (vertex) + no-output (dithered + undithered). */
    states += lit_n * sec_n * (set_count + dither_n);
    /* l==0 && s==0 zero-output draws for each output set (dithered + undithered). */
    states += set_count * dither_n;
    /* Translucent occluded draws (lit_n), post-scene output set (lit + zero), soft particles. */
    if (desc->occlude)
        states += lit_n;
    if (have_post_set)
        states += lit_n + dither_n;
    if (desc->soft_particle)
        states += 1;
    /* Every colour draw state warms 2 programs (with and without discards), plus 1 depth-only. */
    return states * 2 + 1;
}

bool zr_gpu_warm_up_pays(ZrGpuDevice *d) {
    if (!d)
        return false;
    if (const char *env = std::getenv("ZOHAR_GPU_WARM")) {
        if (std::strcmp(env, "0") == 0)
            return false;
        if (std::strcmp(env, "1") == 0)
            return true;
    }
    return true;
}

uint32_t zr_gpu_vertices(ZrGpuDevice *d, const ZrGpuVertex *vertices, uint32_t count) {
    uint64_t offset = stream_write(d, d->vertex_stream, WGPUBufferUsage_Vertex, vertices,
                                   static_cast<uint64_t>(count) * sizeof(ZrGpuVertex));
    return static_cast<uint32_t>(offset / sizeof(ZrGpuVertex));
}

void zr_gpu_vertex_surface(ZrGpuDevice *d, uint32_t first_vertex, const ZrGpuSurface *surface, uint32_t count) {
    if (count == 0)
        return;
    const uint64_t at = static_cast<uint64_t>(first_vertex) * sizeof(ZrGpuSurface);
    ZDBG_ASSERT(at >= d->surface_stream.used);
    stream_write(d, d->surface_stream, WGPUBufferUsage_Vertex, surface,
                 static_cast<uint64_t>(count) * sizeof(ZrGpuSurface), at);
}

void zr_gpu_second_vertices(ZrGpuDevice *d, uint32_t first_vertex, const ZrGpuVertex *second, uint32_t count) {
    if (count == 0)
        return;
    const uint64_t at = static_cast<uint64_t>(first_vertex) * sizeof(ZrGpuVertex);
    ZDBG_ASSERT(at >= d->second_stream.used);
    stream_write(d, d->second_stream, WGPUBufferUsage_Vertex, second, static_cast<uint64_t>(count) * sizeof(ZrGpuVertex),
                 at);
}

uint32_t zr_gpu_indices(ZrGpuDevice *d, const uint32_t *indices, uint32_t count, uint32_t base_vertex) {
    if (base_vertex != 0) {
        d->index_scratch.resize(count);
        for (uint32_t i = 0; i < count; i++)
            d->index_scratch[i] = indices[i] + base_vertex;
        indices = d->index_scratch.data();
    }
    uint64_t offset = stream_write(d, d->index_stream, WGPUBufferUsage_Index, indices,
                                   static_cast<uint64_t>(count) * sizeof(uint32_t));
    return static_cast<uint32_t>(offset / sizeof(uint32_t));
}

void zr_gpu_pass_begin(ZrGpuDevice *d, ZrGpuTexture *color, ZrGpuTexture *depth_mask, const ZrGpuClear *clear) {
    zr_gpu_pass_begin_outputs(d, color, nullptr, depth_mask, clear);
}

void zr_gpu_pass_begin_outputs(ZrGpuDevice *d, ZrGpuTexture *color, ZrGpuTexture *const *outputs,
                               ZrGpuTexture *depth_mask, const ZrGpuClear *clear) {
    end_open_pass(d);
    ZDBG_ASSERT(color != nullptr || (depth_mask != nullptr && outputs == nullptr));
    Cmd cmd;
    cmd.type = CmdType::PassBegin;
    cmd.color = color;
    cmd.depth = depth_mask;
    if (clear)
        cmd.clear = *clear;
    d->pass_outputs = 0;
    for (int k = 0; color && outputs && k < ZR_GPU_OUTPUT_KINDS; k++) {
        cmd.outputs[k] = outputs[k];
        if (outputs[k]) {
            ZDBG_ASSERT(outputs[k]->width == color->width && outputs[k]->height == color->height &&
                        outputs[k]->format == zr_gpu_output_format(k));
            d->pass_outputs |= 1 << k;
        }
    }
    d->commands.push_back(cmd);
    d->in_pass = true;
    d->pass_color = color;
    d->pass_depth = depth_mask;
    d->pass_has_depth = depth_mask != nullptr;
    d->pass_depth_read_only = false;
}

void zr_gpu_pass_begin_depth_read_only(ZrGpuDevice *d, ZrGpuTexture *color, ZrGpuTexture *const *outputs,
                                       ZrGpuTexture *depth_mask) {
    end_open_pass(d);
    ZDBG_ASSERT(color != nullptr && depth_mask != nullptr);
    Cmd cmd;
    cmd.type = CmdType::PassBegin;
    cmd.color = color;
    cmd.depth = depth_mask;
    cmd.depth_read_only = depth_mask != nullptr;
    d->pass_outputs = 0;
    for (int k = 0; color && outputs && k < ZR_GPU_OUTPUT_KINDS; k++) {
        cmd.outputs[k] = outputs[k];
        if (outputs[k]) {
            ZDBG_ASSERT(outputs[k]->width == color->width && outputs[k]->height == color->height &&
                        outputs[k]->format == zr_gpu_output_format(k));
            d->pass_outputs |= 1 << k;
        }
    }
    d->commands.push_back(cmd);
    d->in_pass = true;
    d->pass_color = color;
    d->pass_depth = depth_mask;
    d->pass_has_depth = depth_mask != nullptr;
    d->pass_depth_read_only = cmd.depth_read_only;
}

bool zr_gpu_outputs_supported(ZrGpuDevice *d, int outputs) {
    outputs &= kOutputSets - 1;
    if (outputs == 0)
        return true;
    if (d->output_support[outputs] != 0)
        return d->output_support[outputs] > 0;
    d->output_support[outputs] = -1;
    if (const char *env = std::getenv("ZOHAR_GPU_OUTPUTS")) {
        if (env[0] == '0')
            return false;
    }
    /* A texture of each format, and the pipelines that write the motion, that write zeros and
     * that write nothing to the outputs. */
    ZrGpuPipelineDesc descs[3] = {};
    for (int i = 0; i < 3; i++) {
        descs[i].color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
        descs[i].has_depth = 1;
        descs[i].depth_write = 1;
        descs[i].outputs = static_cast<uint8_t>(outputs);
        descs[i].output_write = i == 2 ? 0 : static_cast<uint8_t>(outputs);
        descs[i].output_source = static_cast<uint8_t>(i == 0 ? ZR_GPU_OUTPUT_VERTEX : ZR_GPU_OUTPUT_ZERO);
    }
    wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    bool made = true;
    for (int k = 0; k < ZR_GPU_OUTPUT_KINDS; k++) {
        if (!(outputs & (1 << k)))
            continue;
        ZrGpuTexture *t = zr_gpu_texture_create(d, 4, 4, zr_gpu_output_format(k), ZR_GPU_USAGE_TARGET);
        made = made && t;
        zr_gpu_texture_destroy(d, t);
    }
    for (const ZrGpuPipelineDesc &desc : descs)
        made = zr_gpu_pipeline_get(d, &desc)->pipeline && made;
    made = scope_passed(d) && made;
    if (!made) {
        /* The pipelines are not found again by their keys. */
        for (const ZrGpuPipelineDesc &desc : descs) {
            auto it = d->pipelines.find(pipeline_key(desc));
            if (it != d->pipelines.end()) {
                delete it->second;
                d->pipelines.erase(it);
            }
            auto handle = d->handles.find(pipeline_handle_key(desc, 0, true));
            if (handle != d->handles.end()) {
                if (handle->second)
                    wgpuRenderPipelineRelease(handle->second);
                d->handles.erase(handle);
            }
        }
        zlog_write(log_channel(), ZLOG_WARN, "the extra outputs (set %d) cannot be drawn on this device", outputs);
        return false;
    }
    d->output_support[outputs] = 1;
    return true;
}

bool zr_gpu_lighting_supported(ZrGpuDevice *d) {
    if (d->lighting_support != 0)
        return d->lighting_support > 0;
    d->lighting_support = -1;
    ZrGpuPipelineDesc desc = {};
    desc.color_mask = ZR_COLOR_MASK_RGB | ZR_COLOR_MASK_ALPHA;
    desc.has_depth = 1;
    desc.depth_write = 1;
    desc.lighting = 1;
    wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    const bool made = zr_gpu_pipeline_get(d, &desc)->pipeline != nullptr;
    if (!scope_passed(d) || !made) {
        auto it = d->pipelines.find(pipeline_key(desc));
        if (it != d->pipelines.end()) {
            delete it->second;
            d->pipelines.erase(it);
        }
        auto handle = d->handles.find(pipeline_handle_key(desc, 0, true));
        if (handle != d->handles.end()) {
            if (handle->second)
                wgpuRenderPipelineRelease(handle->second);
            d->handles.erase(handle);
        }
        zlog_write(log_channel(), ZLOG_WARN, "per-pixel lighting cannot be drawn on this device");
        return false;
    }
    d->lighting_support = 1;
    return true;
}

uint32_t zr_gpu_lighting(ZrGpuDevice *d, const ZrGpuLighting *records, uint32_t count) {
    const uint32_t first = static_cast<uint32_t>(d->lighting.size());
    d->lighting.insert(d->lighting.end(), records, records + count);
    return first;
}

namespace {

/* Adds a draw, or extends the one before it when it continues it with the same state. */
void push_draw(ZrGpuDevice *d, const Cmd &cmd) {
    d->stats.draws_recorded++;
    if (!d->commands.empty()) {
        Cmd &last = d->commands.back();
        if (last.type == CmdType::Draw && last.indexed == cmd.indexed && last.first + last.count == cmd.first &&
            last.vertex_buffer == cmd.vertex_buffer && last.index_buffer == cmd.index_buffer &&
            last.surface_buffer == cmd.surface_buffer && last.base_vertex == cmd.base_vertex &&
            last.second_buffer == cmd.second_buffer && last.second_offset == cmd.second_offset &&
            last.texture2 == cmd.texture2 && last.sampler2 == cmd.sampler2 &&
            last.pipeline == cmd.pipeline && last.texture == cmd.texture && last.sampler == cmd.sampler &&
            last.uniform == cmd.uniform && last.scissor == cmd.scissor && last.blend_constant == cmd.blend_constant &&
            (!cmd.scissor || (last.sx == cmd.sx && last.sy == cmd.sy && last.sw == cmd.sw && last.sh == cmd.sh))) {
            last.count += cmd.count;
            return;
        }
    }
    d->commands.push_back(cmd);
}

/* The pipeline of draw k of a state's plan for the factors above 1.0. The first of two draws
 * leaves a value in the target's red, green and blue for the second to finish: it writes neither
 * the alpha, the depth, the mask nor the extra outputs. */
ZrGpuPipeline *above_pipeline(ZrGpuDevice *d, ZrGpuPipeline *p, int k) {
    if (!p->above[k]) {
        const ZrGpuPipelineDesc desc = above_part_desc(p->desc, p->above_plan, k);
        p->above[k] = create_pipeline(d, desc, &p->above_plan.draws[k], k + 1);
    }
    return p->above[k];
}

/* Clamps negative RGB produced by Subtract / ReverseSubtract blends on RGBA16F targets to 0
 * in-place via hardware WGPUBlendOperation_Max with source = (0, 0, 0). */
ZrGpuPipeline *zero_clamp_pipeline(ZrGpuDevice *d, ZrGpuPipeline *p) {
    if (!p->zero_clamp) {
        const ZrGpuPipelineDesc desc = zero_clamp_desc(p->desc);
        const AboveDraw clamp_op = zero_clamp_above_op();
        p->zero_clamp = create_pipeline(d, desc, &clamp_op, 3, p->discards);
    }
    return p->zero_clamp;
}

/* The vertex of a draw from the streams at position i of its range, or null outside what the
 * streams hold. */
const ZrGpuVertex *stream_vertex(const ZrGpuDevice *d, bool indexed, uint32_t first, uint32_t i) {
    uint64_t vertex = static_cast<uint64_t>(first) + i;
    if (indexed) {
        const uint64_t at = vertex * sizeof(uint32_t);
        if (at + sizeof(uint32_t) > d->index_stream.shadow.size())
            return nullptr;
        uint32_t index;
        std::memcpy(&index, d->index_stream.shadow.data() + at, sizeof(index));
        vertex = index;
    }
    const uint64_t at = vertex * sizeof(ZrGpuVertex);
    if (at + sizeof(ZrGpuVertex) > d->vertex_stream.shadow.size())
        return nullptr;
    return reinterpret_cast<const ZrGpuVertex *>(d->vertex_stream.shadow.data() + at);
}

/* The highest alpha, on the console's scale, that a pixel of a draw can have after the texture
 * function. */
double draw_alpha_high(const ZrGpuDevice *d, const ZrGpuTexture *texture, const ZrGpuDrawParams *params,
                       bool indexed, uint32_t first, uint32_t count, WGPUBuffer vertex_buffer) {
    double vertex = 255;
    if (vertex_buffer) {
        if (params->vertex_alpha_known)
            vertex = params->vertex_alpha_high;
    } else {
        int high = 0;
        for (uint32_t i = 0; i < count; i++) {
            const ZrGpuVertex *v = stream_vertex(d, indexed, first, i);
            if (!v) {
                high = 255;
                break;
            }
            high = std::max<int>(high, v->a);
        }
        vertex = high;
    }
    if (!texture || !params->tcc)
        return vertex;
    const double texel = (params->texture_is_target || texture->alpha_norm) ? 128 : texture->alpha_high;
    switch (params->tfx) {
    case ZR_TFX_MODULATE: return std::min(texel * vertex / 128.0, 255.0);
    case ZR_TFX_HIGHLIGHT: return std::min(texel + vertex, 255.0);
    default: return texel;
    }
}

/* Whether two primitives of a draw cover a pixel in common. Triangles are separated by an axis
 * across one of their edges (touching counts as apart: the rasteriser gives a pixel on a shared
 * edge to one of them), lines and points by their boxes grown by a pixel. A triangle without area
 * covers nothing. */
bool primitives_overlap(const ZrGpuVertex *const *a, const ZrGpuVertex *const *b, uint32_t corners) {
    float box_a[4] = {a[0]->x, a[0]->y, a[0]->x, a[0]->y}, box_b[4] = {b[0]->x, b[0]->y, b[0]->x, b[0]->y};
    for (uint32_t i = 1; i < corners; i++) {
        box_a[0] = std::min(box_a[0], a[i]->x);
        box_a[1] = std::min(box_a[1], a[i]->y);
        box_a[2] = std::max(box_a[2], a[i]->x);
        box_a[3] = std::max(box_a[3], a[i]->y);
        box_b[0] = std::min(box_b[0], b[i]->x);
        box_b[1] = std::min(box_b[1], b[i]->y);
        box_b[2] = std::max(box_b[2], b[i]->x);
        box_b[3] = std::max(box_b[3], b[i]->y);
    }
    if (corners < 3) {
        return box_a[0] - 1 <= box_b[2] + 1 && box_b[0] - 1 <= box_a[2] + 1 && box_a[1] - 1 <= box_b[3] + 1 &&
               box_b[1] - 1 <= box_a[3] + 1;
    }
    if (box_a[2] <= box_b[0] || box_b[2] <= box_a[0] || box_a[3] <= box_b[1] || box_b[3] <= box_a[1])
        return false;
    auto area = [](const ZrGpuVertex *const *t) {
        return (t[1]->x - t[0]->x) * (t[2]->y - t[0]->y) - (t[2]->x - t[0]->x) * (t[1]->y - t[0]->y);
    };
    if (area(a) == 0 || area(b) == 0)
        return false;
    for (const ZrGpuVertex *const *t : {a, b}) {
        for (int e = 0; e < 3; e++) {
            const ZrGpuVertex *p0 = t[e], *p1 = t[(e + 1) % 3];
            const double nx = -(static_cast<double>(p1->y) - p0->y), ny = static_cast<double>(p1->x) - p0->x;
            double low_a = 1e300, high_a = -1e300, low_b = 1e300, high_b = -1e300;
            for (int i = 0; i < 3; i++) {
                const double pa = nx * a[i]->x + ny * a[i]->y, pb = nx * b[i]->x + ny * b[i]->y;
                low_a = std::min(low_a, pa);
                high_a = std::max(high_a, pa);
                low_b = std::min(low_b, pb);
                high_b = std::max(high_b, pb);
            }
            if (high_a <= low_b || high_b <= low_a)
                return false;
        }
    }
    return true;
}

/* Cuts the primitives of a draw from the streams into runs in which no two overlap, and gives
 * the first primitive of each run. A run holds at most kRunLength primitives, which bounds the
 * comparisons. */
void overlap_runs(const ZrGpuDevice *d, int topology, bool indexed, uint32_t first, uint32_t count,
                  std::vector<uint32_t> &starts) {
    const uint32_t kRunLength = 64;
    const uint32_t corners = topology == ZR_TOPOLOGY_TRIANGLES ? 3 : topology == ZR_TOPOLOGY_LINES ? 2 : 1;
    const uint32_t primitives = count / corners;
    starts.clear();
    std::vector<const ZrGpuVertex *> run;
    uint32_t start = 0;
    bool alone = false; /* the primitive before has no vertices in the streams: a run of its own */
    for (uint32_t i = 0; i < primitives; i++) {
        const ZrGpuVertex *corner[3] = {};
        bool known = true;
        for (uint32_t k = 0; k < corners; k++) {
            corner[k] = stream_vertex(d, indexed, first, i * corners + k);
            known = known && corner[k];
        }
        bool apart = known && !alone && i > start && i - start < kRunLength;
        for (size_t j = 0; apart && j < run.size(); j += corners)
            apart = !primitives_overlap(&run[j], corner, corners);
        if (!apart) {
            starts.push_back(i);
            start = i;
            run.clear();
        }
        if (known)
            run.insert(run.end(), corner, corner + corners);
        alone = !known;
    }
}

/* Whether a draw asks for nothing but its texture times the vertex color (fs_plain of draw.wgsl). */
bool plain_fits(const ZrGpuPipeline *p, const ZrGpuDrawParams &params, const DrawUniform &u) {
    const uint32_t textured = (u.packed0[0] >> 6) & 3u;
    return plain_state(p->desc) && textured != 0 && params.tfx == 0 && !params.fog_enable && params.alpha_aa == 0 &&
           params.sample_filter == 0 && (u.packed0[1] & ~0xBu) == 0 && u.light[1] == 0 && u.levels[2] == 0.0f &&
           u.levels[3] >= 0.0f && u.bias[0] == 0.0f && u.bias[1] == 0.0f;
}

/* The pipeline of a draw that keeps every pixel: without discards, so that the depth test runs before its fragment
 * stage, and with the short program where that is enough. */
ZrGpuPipeline *kept_all_pipeline(ZrGpuDevice *d, ZrGpuPipeline *p, const ZrGpuDrawParams &params, const DrawUniform &u) {
    const bool plain = plain_fits(p, params, u);
    ZrGpuPipeline *&kept = plain ? p->plain : p->kept_all;
    if (!kept)
        kept = create_pipeline(d, p->desc, nullptr, 0, false, plain);
    return kept;
}

void record_draw(ZrGpuDevice *d, ZrGpuPipeline *p, ZrGpuTexture *texture, int sampler, bool indexed, uint32_t first,
                 uint32_t count, const ZrGpuDrawParams *params, WGPUBuffer vertex_buffer = nullptr,
                 WGPUBuffer index_buffer = nullptr, int32_t base_vertex = 0, WGPUBuffer surface_buffer = nullptr,
                 WGPUBuffer second_buffer = nullptr, uint64_t second_offset = 0) {
    if (!d->in_pass || (!d->pass_color && !d->pass_depth) || count == 0)
        return;
    ZDBG_ASSERT((p->desc.has_depth != 0) == d->pass_has_depth);
    ZDBG_ASSERT(!p->soft_particle || d->pass_depth_read_only);
    ZDBG_ASSERT(!d->pass_depth_read_only || (!p->desc.depth_write && p->desc.mask_write == ZR_MASK_WRITE_KEEP));
    ZDBG_ASSERT((p->desc.depth_only != 0) == (d->pass_color == nullptr));
    ZDBG_ASSERT(p->desc.depth_only || p->desc.view != ZR_GPU_VIEW_NONE ||
                (p->desc.outputs & (kOutputSets - 1)) == d->pass_outputs);
    if (p->depth_only) {
        const ZrGpuTexture *pc = d->pass_depth;
        const bool spaced = pc->space_width != pc->width || pc->space_height != pc->height;
        DrawUniform u = {};
        u.target_space[0] = static_cast<float>(pc->width);
        u.target_space[1] = static_cast<float>(pc->height);
        u.target_space[2] = spaced ? static_cast<float>(static_cast<double>(pc->width) / pc->space_width) : 1.0f;
        u.target_space[3] = spaced ? static_cast<float>(static_cast<double>(pc->height) / pc->space_height) : 1.0f;
        Cmd cmd;
        cmd.type = CmdType::Draw;
        cmd.pipeline = p;
        cmd.first = first;
        cmd.count = count;
        cmd.indexed = indexed;
        cmd.uniform = uniform_of(d, u);
        if (params && params->scissor_enable != 0) {
            cmd.scissor = true;
            cmd.sx = params->scissor_x;
            cmd.sy = params->scissor_y;
            cmd.sw = params->scissor_w;
            cmd.sh = params->scissor_h;
            if (spaced) {
                auto edge = [](int64_t v, int size, int space) {
                    const int64_t n = v * size;
                    return static_cast<int>(n >= 0 ? (n + space - 1) / space : -((-n) / space));
                };
                const int x0 = edge(cmd.sx, pc->width, pc->space_width),
                          x1 = edge(int64_t(cmd.sx) + cmd.sw, pc->width, pc->space_width);
                const int y0 = edge(cmd.sy, pc->height, pc->space_height),
                          y1 = edge(int64_t(cmd.sy) + cmd.sh, pc->height, pc->space_height);
                cmd.sx = x0;
                cmd.sy = y0;
                cmd.sw = x1 - x0;
                cmd.sh = y1 - y0;
            }
        }
        cmd.vertex_buffer = vertex_buffer;
        cmd.index_buffer = index_buffer;
        cmd.base_vertex = base_vertex;
        push_draw(d, cmd);
        return;
    }
    if (p->reads_surface && !surface_buffer) {
        /* The surface stream reaches every vertex a draw of the streams without indices names. The
         * library does not check indexed draws: the caller gives the surface of the vertices those
         * name. */
        const uint64_t needed = (indexed ? 1 : static_cast<uint64_t>(first) + count) * sizeof(ZrGpuSurface);
        if (d->surface_stream.used < needed) {
            std::vector<uint8_t> none(static_cast<size_t>(needed - d->surface_stream.used), 0);
            stream_write(d, d->surface_stream, WGPUBufferUsage_Vertex, none.data(), none.size());
        }
    }
    ZrGpuDrawParams defaults = {};
    defaults.tcc = 1;
    defaults.alpha_test = ZR_ATEST_ALWAYS;
    defaults.fix = 128;
    if (!params)
        params = &defaults;
    DrawUniform u = {};
    const ZrGpuTexture *pc = d->pass_color;
    const bool spaced = pc->space_width != pc->width || pc->space_height != pc->height;
    u.target_space[0] = static_cast<float>(pc->width);
    u.target_space[1] = static_cast<float>(pc->height);
    u.target_space[2] = spaced ? static_cast<float>(static_cast<double>(pc->width) / pc->space_width) : 1.0f;
    u.target_space[3] = spaced ? static_cast<float>(static_cast<double>(pc->height) / pc->space_height) : 1.0f;
    /* With point sampling a sample that lies exactly on a texel border takes the texel after it.
     * At one target pixel per unit the samples of a sprite drawn one texel per pixel all lie on
     * borders, and a thirty-second of a texel settles them. A target of another size gets a bias
     * per direction that is smaller than its samples' distance from a border (zr_gpu_tie_bias),
     * in texels for the sprites that zr_2d_sprite draws one texel per unit. */
    const bool point = texture && !(sampler & ZR_SAMPLER_LINEAR);
    /* The bias is in texels of the texture's own size: a texture stored larger than that by a whole
     * factor (zr_gpu_texture_set_scale) takes it times the factor, since the program divides it by
     * the stored size. */
    const float scale = texture ? static_cast<float>(texture->scale) : 1.0f;
    if (point) {
        u.bias[0] = (spaced ? zr_gpu_tie_bias(pc->width, pc->space_width) : (1.0f / 32.0f)) * scale;
        u.bias[1] = (spaced ? zr_gpu_tie_bias(pc->height, pc->space_height) : (1.0f / 32.0f)) * scale;
    }
    const uint32_t tex_flag = texture ? ((params->texture_is_target || texture->alpha_norm) ? 2u : 1u) : 0u;
    const uint32_t rmh_bits = texture && texture->pbr_rmh ? (static_cast<uint32_t>(texture->pbr_rmh->rmh_flags) & 7u) : 0u;
    u.packed0[0] = (static_cast<uint32_t>(params->tfx) & 3u) |
                   ((params->tcc ? 1u : 0u) << 2) |
                   ((static_cast<uint32_t>(params->alpha_test) & 7u) << 3) |
                   (tex_flag << 6) |
                   (static_cast<uint32_t>(params->alpha_ref) << 8) |
                   ((params->fog_enable ? 1u : 0u) << 16) |
                   ((params->alpha_test_invert ? 1u : 0u) << 17) |
                   ((static_cast<uint32_t>(params->alpha_aa) & 3u) << 18) |
                   (rmh_bits << 20) |
                   ((static_cast<uint32_t>(params->sample_filter) & 3u) << 23);
    /* The premultiplication in bits 0..1, the integer arithmetic of the texture function in bit 2,
     * the HDR unclamped flag in bit 3, PBR mode in bit 4, companion normal/RMH presence in bits 5..6,
     * two-channel (RG/BC5) normal map flag in bit 7, and the RGB luminance weights in bits 8..31
     * (one byte each, 0 for none). */
    const bool norm_rg = texture && texture->pbr_normal &&
                         (texture->pbr_normal->format == ZR_GPU_FORMAT_BC5 ||
                          texture->pbr_normal->format == ZR_GPU_FORMAT_RG8);
    const uint32_t pbr_bits = (params->pbr ? 16u : 0u) | (texture && texture->pbr_normal ? 32u : 0u) |
                              (texture && texture->pbr_rmh ? 64u : 0u) | (norm_rg ? 128u : 0u);
    u.packed0[1] = (static_cast<uint32_t>(params->premultiply) & 3u) | (params->integer_color ? 4u : 0u) |
                   (params->hdr ? 8u : 0u) | pbr_bits |
                   (static_cast<uint32_t>(params->luma_weights[0]) << 8) |
                   (static_cast<uint32_t>(params->luma_weights[1]) << 16) |
                   (static_cast<uint32_t>(params->luma_weights[2]) << 24);
    u.packed0[2] = static_cast<uint32_t>(params->fog_r) |
                   (static_cast<uint32_t>(params->fog_g) << 8) |
                   (static_cast<uint32_t>(params->fog_b) << 16) |
                   (static_cast<uint32_t>(params->fix) << 24);
    if (texture && params->levels.mode == ZR_GPU_LEVELS_CARD) {
        /* The card's own level from the level where it starts (kCardLevelStart), with the bias of the
         * device (zr_gpu_set_texture_level_bias), and the anisotropy where every filter is linear. */
        const ZrGpuTextureLevels &l = params->levels;
        u.levels[0] = d->texture_level_bias;
        u.levels[1] = kCardLevelStart;
        u.levels[3] = -1.0f;
        sampler |= kSamplerLevels;
        if ((l.min_linear != 0) != ((sampler & ZR_SAMPLER_LINEAR) != 0))
            sampler |= kSamplerMinOther;
        sampler |= zr_gpu_sampler_anisotropy(l.anisotropy, sampler) << kSamplerAnisotropyShift;
    } else if (texture && texture->levels > 1 && params->levels.mode != ZR_GPU_LEVELS_NONE) {
        const ZrGpuTextureLevels &l = params->levels;
        const float highest = static_cast<float>(std::min<int>(l.max_level, texture->levels - 1));
        u.levels[0] = l.k;
        u.levels[1] = l.scale;
        u.levels[2] = l.mode == ZR_GPU_LEVELS_NEAREST ? -highest : highest;
        u.levels[3] = l.q_scale > 0.0f ? l.q_scale : 1.0f;
        sampler |= kSamplerLevels;
        if ((l.min_linear != 0) != ((sampler & ZR_SAMPLER_LINEAR) != 0))
            sampler |= kSamplerMinOther;
    }
    if (p->lit) {
        /* A lit draw without a record of this encode is not drawn. */
        if (params->lighting == 0 || params->lighting > d->lighting.size())
            return;
        u.light[0] = params->lighting - 1;
    }
    /* The share of the reflection strip (low byte) and packed contact ID (high 16 bits). */
    u.light[3] = static_cast<uint32_t>(params->reflect) | (static_cast<uint32_t>(params->contact) << 16);
    if (p->second) {
        const auto &s = params->second;
        /* The layer's texture, with the bias of point sampling as for the first layer's. */
        const bool point2 = s.texture && !(s.sampler & ZR_SAMPLER_LINEAR);
        const uint32_t tex2_flag = s.texture ? (s.texture->alpha_norm ? 2u : 1u) : 0u;
        const float scale2 = s.texture ? static_cast<float>(s.texture->scale) : 1.0f;
        if (point2) {
            u.bias[2] = (spaced ? zr_gpu_tie_bias(pc->width, pc->space_width) : (1.0f / 32.0f)) * scale2;
            u.bias[3] = (spaced ? zr_gpu_tie_bias(pc->height, pc->space_height) : (1.0f / 32.0f)) * scale2;
        }
        u.packed0[3] = (static_cast<uint32_t>(s.tfx) & 3u) |
                       ((s.tcc ? 1u : 0u) << 2) |
                       ((static_cast<uint32_t>(s.alpha_test) & 7u) << 3) |
                       (tex2_flag << 6) |
                       (static_cast<uint32_t>(s.alpha_ref) << 8) |
                       ((s.fog_enable ? 1u : 0u) << 16) |
                       ((static_cast<uint32_t>(s.premultiply) & 3u) << 17) |
                       ((s.integer_color ? 1u : 0u) << 19) |
                       ((static_cast<uint32_t>(s.blend) & 3u) << 20) |
                       ((s.write_alpha ? 1u : 0u) << 22);
        u.packed1[0] = static_cast<uint32_t>(s.fog_r) |
                       (static_cast<uint32_t>(s.fog_g) << 8) |
                       (static_cast<uint32_t>(s.fog_b) << 16) |
                       (static_cast<uint32_t>(s.fix) << 24);
        /* The second layer's light needs the lit program, and a record of this encode. */
        if (p->lit && s.lighting != 0 && s.lighting <= d->lighting.size())
            u.light[2] = s.lighting;
        if (!second_buffer) {
            /* The second stream reaches every vertex a draw of the streams without indices names, as
             * the surface stream does. */
            const uint64_t needed = (indexed ? 1 : static_cast<uint64_t>(first) + count) * sizeof(ZrGpuVertex);
            if (d->second_stream.used < needed) {
                std::vector<uint8_t> none(static_cast<size_t>(needed - d->second_stream.used), 0);
                stream_write(d, d->second_stream, WGPUBufferUsage_Vertex, none.data(), none.size());
            }
        }
    }
    Cmd cmd;
    cmd.type = CmdType::Draw;
    cmd.pipeline = p;
    if (p->occlude)
        d->occluded_recorded = true;
    if (p->soft_particle)
        d->soft_depth_recorded = true;
    cmd.texture = texture;
    cmd.sampler = sampler;
    cmd.first = first;
    cmd.count = count;
    cmd.indexed = indexed;
    cmd.uniform = uniform_of(d, u);
    cmd.scissor = params->scissor_enable != 0;
    cmd.sx = params->scissor_x;
    cmd.sy = params->scissor_y;
    cmd.sw = params->scissor_w;
    cmd.sh = params->scissor_h;
    if (cmd.scissor && spaced) {
        /* The pixels whose samples lie inside the rectangle of the drawing space: a target pixel
         * k samples the space at k * space / size, so the rectangle [x, x + w) holds the pixels
         * from ceil(x * size / space) to ceil((x + w) * size / space). */
        auto edge = [](int64_t v, int size, int space) {
            const int64_t n = v * size;
            return static_cast<int>(n >= 0 ? (n + space - 1) / space : -((-n) / space));
        };
        const int x0 = edge(cmd.sx, pc->width, pc->space_width), x1 = edge(int64_t(cmd.sx) + cmd.sw, pc->width, pc->space_width);
        const int y0 = edge(cmd.sy, pc->height, pc->space_height),
                  y1 = edge(int64_t(cmd.sy) + cmd.sh, pc->height, pc->space_height);
        cmd.sx = x0;
        cmd.sy = y0;
        cmd.sw = x1 - x0;
        cmd.sh = y1 - y0;
    }
    cmd.blend_constant = std::min(params->fix / 128.0f, 1.0f);
    cmd.vertex_buffer = vertex_buffer;
    cmd.index_buffer = index_buffer;
    cmd.base_vertex = base_vertex;
    cmd.surface_buffer = surface_buffer;
    if (p->second) {
        /* Null for the second stream, whose buffer is taken when the draw is encoded. */
        cmd.second_buffer = second_buffer;
        cmd.second_offset = second_buffer ? second_offset : 0;
        cmd.texture2 = params->second.texture;
        cmd.sampler2 = params->second.sampler;
    }
    auto emit_draw = [&](const Cmd &c, const DrawUniform &cu, ZrGpuPipeline *base_p, uint32_t clamp_keep) {
        push_draw(d, c);
        if (base_p->needs_zero_clamp) {
            Cmd cl = c;
            cl.pipeline = zero_clamp_pipeline(d, base_p);
            DrawUniform clu = cu;
            clu.light[1] = clamp_keep | form_word(0, 0, 0, 0);
            cl.uniform = uniform_of(d, clu);
            cl.surface_buffer = nullptr;
            cl.second_buffer = nullptr;
            cl.texture2 = nullptr;
            push_draw(d, cl);
        }
    };
    const AbovePlan &plan = p->above_plan;
    if (plan.count == 0) {
        /* A draw that keeps every pixel takes the pipeline without discards, whose depth test runs
         * before its fragment stage. */
        if (params->alpha_test == ZR_ATEST_ALWAYS && !params->alpha_test_invert && p->desc.view == ZR_GPU_VIEW_NONE) {
            cmd.pipeline = kept_all_pipeline(d, p, *params, u);
        }
        emit_draw(cmd, u, cmd.pipeline, 0u);
        return;
    }
    /* The pixels whose blend factor is above 1.0 take the draws of the plan. With FIX that is
     * every pixel or none. With the source alpha, the pixels up to 1.0 keep the state's own draw
     * and the others the plan's, each draw leaving out the other's pixels (blend_part of
     * draw.wgsl), where the alpha can reach above 128 at all. */
    const bool by_fix = p->desc.blend_c % 4 == ZR_SEL_FIX;
    if (by_fix ? params->fix <= 128 : draw_alpha_high(d, texture, params, indexed, first, count, vertex_buffer) <= 128.25) {
        if (params->alpha_test == ZR_ATEST_ALWAYS && !params->alpha_test_invert && p->desc.view == ZR_GPU_VIEW_NONE) {
            cmd.pipeline = kept_all_pipeline(d, p, *params, u);
        }
        emit_draw(cmd, u, cmd.pipeline, 0u);
        return;
    }
    const int topology = p->desc.topology % 3;
    const uint32_t corners = topology == ZR_TOPOLOGY_TRIANGLES ? 3 : topology == ZR_TOPOLOGY_LINES ? 2 : 1;
    const uint32_t keep_low = by_fix ? 0u : 1u, keep_high = by_fix ? 0u : 2u, factor_fix = by_fix ? 4u : 0u;
    ZrGpuPipeline *parts[2] = {above_pipeline(d, p, 0), plan.count > 1 ? above_pipeline(d, p, 1) : nullptr};
    auto draw_range = [&](uint32_t from, uint32_t n) {
        Cmd part = cmd;
        part.first = from;
        part.count = n;
        if (!by_fix) {
            DrawUniform low = u;
            low.light[1] = keep_low;
            part.uniform = uniform_of(d, low);
            emit_draw(part, low, p, keep_low);
        }
        for (int k = 0; k < plan.count; k++) {
            DrawUniform high = u;
            high.light[1] = keep_high | factor_fix | plan.draws[k].form;
            part.pipeline = parts[k];
            part.uniform = uniform_of(d, high);
            emit_draw(part, high, parts[k], keep_high | factor_fix);
        }
    };
    /* One draw of the plan gives every pixel its result where the state's own draw does not take
     * part. Otherwise a pixel must see the draws in the order of its primitives: the primitives
     * are cut into runs in which none overlaps another, and each run takes every draw before the
     * next. A draw from buffers of compute work, whose vertices the device does not see, goes
     * primitive by primitive. */
    if (by_fix && plan.count == 1) {
        draw_range(first, count);
        return;
    }
    if (vertex_buffer) {
        for (uint32_t at = 0; at + corners <= count; at += corners)
            draw_range(first + at, corners);
        return;
    }
    overlap_runs(d, topology, indexed, first, count, d->run_starts);
    for (size_t r = 0; r < d->run_starts.size(); r++) {
        const uint32_t from = d->run_starts[r];
        const uint32_t to = r + 1 < d->run_starts.size() ? d->run_starts[r + 1] : count / corners;
        draw_range(first + from * corners, (to - from) * corners);
    }
}

} // namespace

void zr_gpu_draw(ZrGpuDevice *d, ZrGpuPipeline *p, ZrGpuTexture *texture, int sampler, uint32_t first_vertex,
                 uint32_t count, const ZrGpuDrawParams *params) {
    record_draw(d, p, texture, sampler, false, first_vertex, count, params);
}

void zr_gpu_draw_indexed(ZrGpuDevice *d, ZrGpuPipeline *p, ZrGpuTexture *texture, int sampler, uint32_t first_index,
                         uint32_t count, const ZrGpuDrawParams *params) {
    record_draw(d, p, texture, sampler, true, first_index, count, params);
}

void zr_gpu_pass_end(ZrGpuDevice *d) {
    if (!d->in_pass)
        return;
    /* A pass that clears nothing and draws nothing changes nothing, and is left out. */
    if (!d->commands.empty() && d->commands.back().type == CmdType::PassBegin) {
        const ZrGpuClear &clear = d->commands.back().clear;
        if (!clear.clear_color && !clear.clear_depth && !clear.clear_mask && !clear.clear_outputs) {
            d->commands.pop_back();
            d->in_pass = false;
            d->pass_depth_read_only = false;
            return;
        }
    }
    Cmd cmd;
    cmd.type = CmdType::PassEnd;
    d->commands.push_back(cmd);
    d->in_pass = false;
    d->pass_depth_read_only = false;
}

void zr_gpu_copy(ZrGpuDevice *d, ZrGpuTexture *from, ZrGpuTexture *to) {
    zr_gpu_copy_rect(d, from, to, 0, 0, from->width, from->height);
}

void zr_gpu_copy_rect(ZrGpuDevice *d, ZrGpuTexture *from, ZrGpuTexture *to, int x, int y, int width, int height) {
    const int x0 = std::clamp(x, 0, from->width), y0 = std::clamp(y, 0, from->height);
    const int x1 = std::clamp(x + width, x0, from->width), y1 = std::clamp(y + height, y0, from->height);
    end_open_pass(d);
    if (x1 == x0 || y1 == y0)
        return;
    ZDBG_ASSERT(from->width == to->width && from->height == to->height && from->format == to->format);
    Cmd cmd;
    cmd.type = CmdType::Copy;
    cmd.color = from;
    cmd.depth = to;
    cmd.first = static_cast<uint32_t>(x0);
    cmd.base_vertex = y0;
    cmd.count = static_cast<uint32_t>(x1 - x0);
    cmd.uniform = static_cast<uint32_t>(y1 - y0);
    d->commands.push_back(cmd);
    to->alpha_high = std::max(to->alpha_high, from->alpha_high);
}

bool zr_gpu_polygon_lines(ZrGpuDevice *d) {
    return d->polygon_lines;
}

namespace {

/* The passes of zr_gpu_resolve, made on first use. A pass the device cannot build is not tried
 * again. */
bool make_resolve(ZrGpuDevice *d, int kind) {
    if (d->resolve_pipelines[kind])
        return true;
    if (d->resolve_failed[kind])
        return false;
    wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    if (!d->resolve_shader)
        d->resolve_shader = make_shader(d, zr_gpu_shader_views, "views");
    WGPUBindGroupLayoutEntry entries[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    entries[0].binding = 0;
    entries[0].visibility = WGPUShaderStage_Fragment;
    entries[0].buffer.type = WGPUBufferBindingType_Uniform;
    entries[0].buffer.minBindingSize = 32;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    /* The depth aspect is read as an unfilterable float texture. */
    entries[1].binding = kind == ZR_GPU_RESOLVE_DEPTH ? 1 : 2;
    entries[1].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    WGPUBindGroupLayoutDescriptor layout_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    layout_desc.entryCount = 2;
    layout_desc.entries = entries;
    d->resolve_layouts[kind] = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);
    WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pl.bindGroupLayoutCount = 1;
    pl.bindGroupLayouts = &d->resolve_layouts[kind];
    d->resolve_pipeline_layouts[kind] = wgpuDeviceCreatePipelineLayout(d->device, &pl);
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = kColorFormat;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = d->resolve_shader;
    fragment.entryPoint = sv(kind == ZR_GPU_RESOLVE_DEPTH ? "fs_depth" : "fs_heat");
    fragment.targetCount = 1;
    fragment.targets = &target;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.layout = d->resolve_pipeline_layouts[kind];
    pd.vertex.module = d->resolve_shader;
    pd.vertex.entryPoint = sv("vs_full");
    pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pd.primitive.cullMode = WGPUCullMode_None;
    pd.multisample.count = 1;
    pd.multisample.mask = 0xFFFFFFFFu;
    pd.fragment = &fragment;
    WGPURenderPipeline pipeline = wgpuDeviceCreateRenderPipeline(d->device, &pd);
    if (!scope_passed(d) || !pipeline) {
        if (pipeline)
            wgpuRenderPipelineRelease(pipeline);
        d->resolve_failed[kind] = true;
        zlog_write(log_channel(), ZLOG_WARN, "the %s view cannot be drawn on this device",
                   kind == ZR_GPU_RESOLVE_DEPTH ? "depth" : "overdraw");
        return false;
    }
    d->resolve_pipelines[kind] = pipeline;
    if (!d->resolve_uniforms[0]) {
        for (WGPUBuffer &buffer : d->resolve_uniforms)
            buffer = make_buffer(d, 32, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    }
    return true;
}

} // namespace

bool zr_gpu_resolve(ZrGpuDevice *d, ZrGpuTexture *dest, ZrGpuTexture *source, int kind, const float params[8]) {
    if (!dest || !source || (kind != ZR_GPU_RESOLVE_DEPTH && kind != ZR_GPU_RESOLVE_HEAT))
        return false;
    WGPUTextureView view = kind == ZR_GPU_RESOLVE_DEPTH ? source->depth_view : source->view;
    if (!view || source->width != dest->width || source->height != dest->height || !make_resolve(d, kind))
        return false;
    end_open_pass(d);
    WGPUBuffer uniform = d->resolve_uniforms[d->resolve_next];
    d->resolve_next = (d->resolve_next + 1) % 4;
    float block[8] = {};
    if (params)
        std::memcpy(block, params, sizeof(block));
    wgpuQueueWriteBuffer(d->queue, uniform, 0, block, sizeof(block));
    WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    entries[0].binding = 0;
    entries[0].buffer = uniform;
    entries[0].size = sizeof(block);
    entries[1].binding = kind == ZR_GPU_RESOLVE_DEPTH ? 1 : 2;
    entries[1].textureView = view;
    WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    group_desc.layout = d->resolve_layouts[kind];
    group_desc.entryCount = 2;
    group_desc.entries = entries;
    Cmd cmd;
    cmd.type = CmdType::Resolve;
    cmd.color = dest;
    dest->alpha_high = 255;
    cmd.resolve = d->resolve_pipelines[kind];
    cmd.group = wgpuDeviceCreateBindGroup(d->device, &group_desc);
    d->commands.push_back(cmd);
    return true;
}

struct ZrGpuImageProgram {
    WGPURenderPipeline pipeline = nullptr;
    WGPUBindGroupLayout layout = nullptr;
    int inputs[ZR_GPU_IMAGE_INPUTS] = {};
    int input_count = 0;
    int timed = ZR_GPU_TIMED_FLAT;
    bool replaces = false;
    /* The program reads the shadow map of the lit draws at group 1 (zr_gpu_image_program_create_shadowed). */
    bool shadowed = false;
};

struct ZrGpuImageCompute {
    WGPUComputePipeline pipeline = nullptr;
    WGPUBindGroupLayout layout = nullptr;
    int inputs[ZR_GPU_IMAGE_INPUTS] = {};
    int input_count = 0;
    int timed = ZR_GPU_TIMED_FLAT;
};

namespace {
} // namespace

namespace {
ZrGpuImageProgram *image_program_make(ZrGpuDevice *d, const char *source, const char *entry, int format, int blend,
                                      const int *inputs, int input_count, int timed_kind, bool shadowed);
} // namespace

ZrGpuImageProgram *zr_gpu_image_program_create(ZrGpuDevice *d, const char *source, const char *entry, int format,
                                               int blend, const int *inputs, int input_count, int timed_kind) {
    return image_program_make(d, source, entry, format, blend, inputs, input_count, timed_kind, false);
}

ZrGpuImageProgram *zr_gpu_image_program_create_shadowed(ZrGpuDevice *d, const char *source, const char *entry,
                                                        int format, int blend, const int *inputs, int input_count,
                                                        int timed_kind) {
    if (!d)
        return nullptr;
    if (d->image_parallel_compile.load(std::memory_order_relaxed)) {
        if (d->shadow_support <= 0 || !d->lighting_layout)
            return nullptr;
    } else if (!zr_gpu_shadows_supported(d) || !d->lighting_layout) {
        return nullptr;
    }
    return image_program_make(d, source, entry, format, blend, inputs, input_count, timed_kind, true);
}

void zr_gpu_image_parallel_begin(ZrGpuDevice *d) {
    if (!d)
        return;
    if (!d->image_uniforms)
        d->image_uniforms = make_buffer(d, static_cast<uint64_t>(kImageUniformSlots) * kUniformStride,
                                        WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    d->image_parallel_compile.store(true, std::memory_order_release);
}

int zr_gpu_image_parallel_end(ZrGpuDevice *d) {
    if (!d || !d->image_parallel_compile.exchange(false, std::memory_order_acq_rel))
        return 1;
    struct PopState {
        int done = 0;
        int ok = 1;
        ZrGpuDevice *device = nullptr;
    } state;
    state.device = d;
    WGPUPopErrorScopeCallbackInfo callback = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
    callback.mode = WGPUCallbackMode_AllowSpontaneous;
    callback.callback = [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView msg, void *user,
                           void *) {
        PopState *s = static_cast<PopState *>(user);
        if (status != WGPUPopErrorScopeStatus_Success || type != WGPUErrorType_NoError) {
            s->ok = 0;
            if (msg.data) {
                const size_t len = msg.length == WGPU_STRLEN ? std::strlen(msg.data) : msg.length;
                if (len)
                    zlog_write(log_channel(), ZLOG_WARN,
                               "parallel post-pass compile validation failed (%.*s); retrying sequentially",
                               static_cast<int>(std::min<size_t>(len, static_cast<size_t>(INT_MAX))), msg.data);
            }
        }
        s->done = 1;
    };
    callback.userdata1 = &state;
    wgpuDevicePopErrorScope(d->device, callback);
    for (int tries = 0; state.done == 0 && tries < 1000; tries++)
        wgpuDevicePoll(d->device, true, nullptr);
    return state.ok;
}

namespace {
ZrGpuImageProgram *image_program_make(ZrGpuDevice *d, const char *source, const char *entry, int format, int blend,
                                      const int *inputs, int input_count, int timed_kind, bool shadowed) {
    if (!d || !source || !entry || input_count < 0 || input_count > ZR_GPU_IMAGE_INPUTS)
        return nullptr;
    const bool parallel = d->image_parallel_compile.load(std::memory_order_acquire);
    if (!parallel)
        wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    WGPUShaderModule module = make_shader(d, source, entry);
    WGPUBindGroupLayoutEntry entries[2 + ZR_GPU_IMAGE_INPUTS];
    for (WGPUBindGroupLayoutEntry &e : entries)
        e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    entries[0].binding = 0;
    entries[0].visibility = WGPUShaderStage_Fragment;
    entries[0].buffer.type = WGPUBufferBindingType_Uniform;
    entries[0].buffer.hasDynamicOffset = true;
    entries[0].buffer.minBindingSize = ZR_GPU_IMAGE_UNIFORM_BYTES;
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
    for (int i = 0; i < input_count; i++) {
        WGPUBindGroupLayoutEntry &e = entries[2 + i];
        e.binding = static_cast<uint32_t>(2 + i);
        e.visibility = WGPUShaderStage_Fragment;
        e.texture.viewDimension = WGPUTextureViewDimension_2D;
        e.texture.sampleType =
            (inputs[i] == ZR_GPU_IMAGE_FLOAT || inputs[i] == ZR_GPU_IMAGE_SRGB) ? WGPUTextureSampleType_Float
            : inputs[i] == ZR_GPU_IMAGE_UINT                                    ? WGPUTextureSampleType_Uint
                                                                                : WGPUTextureSampleType_UnfilterableFloat;
    }
    WGPUBindGroupLayoutDescriptor layout_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    layout_desc.entryCount = static_cast<size_t>(2 + input_count);
    layout_desc.entries = entries;
    WGPUBindGroupLayout layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);
    WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pl.bindGroupLayoutCount = 1;
    pl.bindGroupLayouts = &layout;
    /* A program that reads the shadow map takes the lighting group of the lit draws after its own. */
    WGPUBindGroupLayout both[2] = {layout, d->lighting_layout};
    if (shadowed) {
        pl.bindGroupLayoutCount = 2;
        pl.bindGroupLayouts = both;
    }
    WGPUPipelineLayout pipeline_layout = wgpuDeviceCreatePipelineLayout(d->device, &pl);
    WGPUBlendState blend_state = WGPU_BLEND_STATE_INIT;
    blend_state.color.operation = WGPUBlendOperation_Add;
    blend_state.alpha.operation = WGPUBlendOperation_Add;
    blend_state.alpha.srcFactor = WGPUBlendFactor_Zero;
    blend_state.alpha.dstFactor = WGPUBlendFactor_One;
    if (blend == ZR_GPU_IMAGE_ADD) {
        blend_state.color.srcFactor = WGPUBlendFactor_One;
        blend_state.color.dstFactor = WGPUBlendFactor_One;
    } else if (blend == ZR_GPU_IMAGE_SCREEN) {
        blend_state.color.srcFactor = WGPUBlendFactor_OneMinusDst;
        blend_state.color.dstFactor = WGPUBlendFactor_One;
    } else {
        blend_state.color.srcFactor = WGPUBlendFactor_Zero;
        blend_state.color.dstFactor = WGPUBlendFactor_Src;
    }
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = library_format(format);
    target.writeMask = WGPUColorWriteMask_All;
    if (blend != ZR_GPU_IMAGE_REPLACE)
        target.blend = &blend_state;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = module;
    fragment.entryPoint = sv(entry);
    fragment.targetCount = 1;
    fragment.targets = &target;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.layout = pipeline_layout;
    pd.vertex.module = module;
    pd.vertex.entryPoint = sv("vs_image");
    pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pd.primitive.cullMode = WGPUCullMode_None;
    pd.multisample.count = 1;
    pd.multisample.mask = 0xFFFFFFFFu;
    pd.fragment = &fragment;
    WGPURenderPipeline pipeline = module ? wgpuDeviceCreateRenderPipeline(d->device, &pd) : nullptr;
    bool passed = true;
    if (!parallel) {
        /* The scope's message goes to the log, since a program of an image pass is the caller's. */
        struct Scope {
            int result = 0;
            std::string message;
        } scope;
        WGPUPopErrorScopeCallbackInfo callback = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
        callback.mode = WGPUCallbackMode_AllowSpontaneous;
        callback.callback = [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message, void *user,
                               void *) {
            Scope *s = static_cast<Scope *>(user);
            s->result = status == WGPUPopErrorScopeStatus_Success && type == WGPUErrorType_NoError ? 1 : -1;
            if (message.data)
                s->message.assign(message.data,
                                  message.length == WGPU_STRLEN ? std::strlen(message.data) : message.length);
        };
        callback.userdata1 = &scope;
        wgpuDevicePopErrorScope(d->device, callback);
        for (int tries = 0; scope.result == 0 && tries < 1000; tries++)
            wgpuDevicePoll(d->device, true, nullptr);
        passed = scope.result == 1;
        if (!passed && !scope.message.empty())
            zlog_write(log_channel(), ZLOG_WARN, "%s: %s", entry, scope.message.c_str());
    }
    if (module)
        wgpuShaderModuleRelease(module);
    if (pipeline_layout)
        wgpuPipelineLayoutRelease(pipeline_layout);
    if (!passed || !pipeline) {
        if (pipeline)
            wgpuRenderPipelineRelease(pipeline);
        if (layout)
            wgpuBindGroupLayoutRelease(layout);
        zlog_write(log_channel(), ZLOG_WARN, "the image pass %s cannot be drawn on this device", entry);
        return nullptr;
    }
    if (!d->image_uniforms)
        d->image_uniforms =
            make_buffer(d, static_cast<uint64_t>(kImageUniformSlots) * kUniformStride,
                        WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    ZrGpuImageProgram *p = new ZrGpuImageProgram();
    p->pipeline = pipeline;
    p->layout = layout;
    p->input_count = input_count;
    for (int i = 0; i < input_count; i++)
        p->inputs[i] = inputs[i];
    p->timed = timed_kind >= 0 && timed_kind < ZR_GPU_TIMED_KINDS ? timed_kind : ZR_GPU_TIMED_FLAT;
    p->replaces = blend == ZR_GPU_IMAGE_REPLACE;
    p->shadowed = shadowed;
    d->image_programs_made.fetch_add(1, std::memory_order_relaxed);
    return p;
}
} // namespace

void zr_gpu_image_program_destroy(ZrGpuDevice *d, ZrGpuImageProgram *p) {
    if (!p)
        return;
    if (d) {
        if (!d->commands.empty()) {
            end_open_pass(d);
            flush_work(d);
        }
        for (auto &entry : d->image_groups) {
            if (entry.program == p) {
                if (entry.group)
                    wgpuBindGroupRelease(entry.group);
                entry = {};
            }
        }
    }
    wgpuRenderPipelineRelease(p->pipeline);
    wgpuBindGroupLayoutRelease(p->layout);
    delete p;
}

bool zr_gpu_image_pass(ZrGpuDevice *d, ZrGpuImageProgram *p, ZrGpuTexture *target, ZrGpuTexture *const *inputs,
                       const void *uniform, int bytes) {
    return zr_gpu_image_pass_rect(d, p, target, inputs, uniform, bytes, nullptr);
}

namespace {

uint64_t image_group_hash(const void *program, ZrGpuTexture *const *inputs, int input_count) {
    uint64_t h = reinterpret_cast<uintptr_t>(program) * 0x9E3779B97F4A7C15ull;
    h ^= static_cast<uint64_t>(input_count);
    for (int i = 0; i < input_count; i++)
        h ^= reinterpret_cast<uintptr_t>(inputs[i]) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    return h;
}

WGPUBindGroup image_group_find(ZrGpuDevice *d, const void *program, ZrGpuTexture *const *inputs, int input_count,
                               uint64_t h) {
    const int base = static_cast<int>(h & static_cast<uint64_t>(ZrGpuDevice::kImageGroupCacheSize - 1));
    for (int k = 0; k < ZrGpuDevice::kImageGroupProbe; k++) {
        auto &entry = d->image_groups[(base + k) & (ZrGpuDevice::kImageGroupCacheSize - 1)];
        if (!entry.group || entry.hash != h || entry.program != program || entry.input_count != input_count)
            continue;
        bool same = true;
        for (int i = 0; i < input_count; i++) {
            if (entry.inputs[i] != inputs[i]) {
                same = false;
                break;
            }
        }
        if (same) {
            entry.used = ++d->image_group_clock;
            return entry.group;
        }
    }
    return nullptr;
}

void image_group_insert(ZrGpuDevice *d, const void *program, ZrGpuTexture *const *inputs, int input_count, uint64_t h,
                        WGPUBindGroup group) {
    const int base = static_cast<int>(h & static_cast<uint64_t>(ZrGpuDevice::kImageGroupCacheSize - 1));
    int slot = -1;
    uint64_t oldest_used = UINT64_MAX;
    int oldest_slot = base;
    for (int k = 0; k < ZrGpuDevice::kImageGroupProbe; k++) {
        const int idx = (base + k) & (ZrGpuDevice::kImageGroupCacheSize - 1);
        const auto &entry = d->image_groups[idx];
        if (!entry.group) {
            slot = idx;
            break;
        }
        if (entry.used < oldest_used) {
            oldest_used = entry.used;
            oldest_slot = idx;
        }
    }
    if (slot < 0) {
        slot = oldest_slot;
        wgpuBindGroupRelease(d->image_groups[slot].group);
        d->image_groups[slot] = {};
    }
    auto &dst = d->image_groups[slot];
    dst.group = group;
    dst.program = program;
    dst.hash = h;
    dst.used = ++d->image_group_clock;
    dst.input_count = input_count;
    for (int i = 0; i < input_count; i++)
        dst.inputs[i] = inputs[i];
}

} // namespace

bool zr_gpu_image_pass_rect(ZrGpuDevice *d, ZrGpuImageProgram *p, ZrGpuTexture *target, ZrGpuTexture *const *inputs,
                            const void *uniform, int bytes, const int rect[4]) {
    if (!d || !p || !target || bytes < 0 || bytes > ZR_GPU_IMAGE_UNIFORM_BYTES)
        return false;
    int area[4] = {0, 0, target->width, target->height};
    if (rect) {
        const int x0 = std::clamp(rect[0], 0, target->width), y0 = std::clamp(rect[1], 0, target->height);
        const int x1 = std::clamp(rect[0] + std::max(rect[2], 0), x0, target->width);
        const int y1 = std::clamp(rect[1] + std::max(rect[3], 0), y0, target->height);
        if (x1 == x0 || y1 == y0)
            return true;
        area[0] = x0;
        area[1] = y0;
        area[2] = x1 - x0;
        area[3] = y1 - y0;
    }
    auto image_view = [](ZrGpuTexture *t, int kind) -> WGPUTextureView {
        if (!t)
            return nullptr;
        if (kind == ZR_GPU_IMAGE_DEPTH)
            return t->depth_view;
        if (kind == ZR_GPU_IMAGE_SRGB) {
            if (WGPUTextureView sv_view = srgb_view_of(t))
                return sv_view;
            return t->format == ZR_GPU_FORMAT_RGBA16F ? t->view : nullptr;
        }
        return t->view;
    };
    for (int i = 0; i < p->input_count; i++) {
        ZrGpuTexture *t = inputs ? inputs[i] : nullptr;
        if (!image_view(t, p->inputs[i]))
            return false;
    }
    end_open_pass(d);
    if (d->image_batch_count >= kImageUniformSlots)
        flush_image_uniforms(d);
    if (d->image_batch_count == 0) {
        d->image_batch_start = d->image_next;
        d->image_uniform_staging.clear();
    }
    const uint64_t offset = static_cast<uint64_t>(d->image_next) * kUniformStride;
    d->image_next = (d->image_next + 1) % kImageUniformSlots;
    const size_t at = d->image_uniform_staging.size();
    d->image_uniform_staging.resize(at + kUniformStride, 0);
    if (uniform && bytes > 0)
        std::memcpy(d->image_uniform_staging.data() + at, uniform, static_cast<size_t>(bytes));
    d->image_batch_count++;
    const uint64_t group_hash = image_group_hash(p, inputs, p->input_count);
    WGPUBindGroup group = image_group_find(d, p, inputs, p->input_count, group_hash);
    if (!group) {
        WGPUBindGroupEntry entries[2 + ZR_GPU_IMAGE_INPUTS];
        for (WGPUBindGroupEntry &e : entries)
            e = WGPU_BIND_GROUP_ENTRY_INIT;
        entries[0].binding = 0;
        entries[0].buffer = d->image_uniforms;
        entries[0].offset = 0;
        entries[0].size = ZR_GPU_IMAGE_UNIFORM_BYTES;
        entries[1].binding = 1;
        entries[1].sampler = d->samplers[ZR_SAMPLER_LINEAR | ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V];
        for (int i = 0; i < p->input_count; i++) {
            ZrGpuTexture *t = inputs[i];
            entries[2 + i].binding = static_cast<uint32_t>(2 + i);
            entries[2 + i].textureView = image_view(t, p->inputs[i]);
        }
        WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        group_desc.layout = p->layout;
        group_desc.entryCount = static_cast<size_t>(2 + p->input_count);
        group_desc.entries = entries;
        group = wgpuDeviceCreateBindGroup(d->device, &group_desc);
        if (!group)
            return false;
        image_group_insert(d, p, inputs, p->input_count, group_hash, group);
    }
    wgpuBindGroupAddRef(group);
    Cmd cmd;
    cmd.type = CmdType::Image;
    cmd.color = target;
    cmd.clear.clear_color =
        p->replaces && area[0] == 0 && area[1] == 0 && area[2] == target->width && area[3] == target->height;
    cmd.sx = area[0];
    cmd.sy = area[1];
    cmd.sw = area[2];
    cmd.sh = area[3];
    cmd.resolve = p->pipeline;
    cmd.timing = p->timed;
    cmd.lit_group = p->shadowed;
    cmd.uniform = static_cast<uint32_t>(offset);
    cmd.group = group;
    d->commands.push_back(cmd);
    target->alpha_high = 255;
    return true;
}

ZrGpuImageCompute *zr_gpu_image_compute_create(ZrGpuDevice *d, const char *source, const char *entry,
                                               const int *textures, int texture_count, int timed_kind) {
    if (!d || !source || !entry || texture_count < 0 || texture_count > ZR_GPU_IMAGE_INPUTS)
        return nullptr;
    const bool parallel = d->image_parallel_compile.load(std::memory_order_acquire);
    if (!parallel)
        wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    WGPUShaderModule module = make_shader(d, source, entry);
    WGPUBindGroupLayout layout = nullptr;
    WGPUPipelineLayout pipeline_layout = nullptr;
    WGPUComputePipeline pipeline = nullptr;
    if (module) {
        WGPUBindGroupLayoutEntry entries[2 + ZR_GPU_IMAGE_INPUTS];
        for (WGPUBindGroupLayoutEntry &e : entries)
            e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        entries[0].binding = 0;
        entries[0].visibility = WGPUShaderStage_Compute;
        entries[0].buffer.type = WGPUBufferBindingType_Uniform;
        entries[0].buffer.hasDynamicOffset = true;
        entries[0].buffer.minBindingSize = ZR_GPU_IMAGE_UNIFORM_BYTES;
        entries[1].binding = 1;
        entries[1].visibility = WGPUShaderStage_Compute;
        entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
        for (int i = 0; i < texture_count; i++) {
            entries[2 + i].binding = static_cast<uint32_t>(2 + i);
            entries[2 + i].visibility = WGPUShaderStage_Compute;
            if (textures[i] == ZR_GPU_IMAGE_STORAGE_RGBA16F) {
                entries[2 + i].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
                entries[2 + i].storageTexture.format = WGPUTextureFormat_RGBA16Float;
                entries[2 + i].storageTexture.viewDimension = WGPUTextureViewDimension_2D;
            } else {
                entries[2 + i].texture.viewDimension = WGPUTextureViewDimension_2D;
                entries[2 + i].texture.sampleType =
                    (textures[i] == ZR_GPU_IMAGE_FLOAT || textures[i] == ZR_GPU_IMAGE_SRGB)
                        ? WGPUTextureSampleType_Float
                        : textures[i] == ZR_GPU_IMAGE_UINT ? WGPUTextureSampleType_Uint
                                                           : WGPUTextureSampleType_UnfilterableFloat;
            }
        }
        WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
        ld.entryCount = static_cast<size_t>(2 + texture_count);
        ld.entries = entries;
        layout = wgpuDeviceCreateBindGroupLayout(d->device, &ld);
        if (layout) {
            WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
            pld.bindGroupLayoutCount = 1;
            pld.bindGroupLayouts = &layout;
            pipeline_layout = wgpuDeviceCreatePipelineLayout(d->device, &pld);
        }
        if (pipeline_layout) {
            WGPUComputePipelineDescriptor pd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
            pd.layout = pipeline_layout;
            pd.compute.module = module;
            pd.compute.entryPoint = sv(entry);
            pipeline = wgpuDeviceCreateComputePipeline(d->device, &pd);
        }
    }
    bool passed = true;
    std::string scope_message;
    if (!parallel) {
        struct Scope {
            int result = 0;
            std::string message;
        } scope;
        WGPUPopErrorScopeCallbackInfo callback = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
        callback.mode = WGPUCallbackMode_AllowSpontaneous;
        callback.callback = [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message, void *user,
                               void *) {
            Scope *s = static_cast<Scope *>(user);
            s->result = status == WGPUPopErrorScopeStatus_Success && type == WGPUErrorType_NoError ? 1 : -1;
            if (message.data)
                s->message.assign(message.data,
                                  message.length == WGPU_STRLEN ? std::strlen(message.data) : message.length);
        };
        callback.userdata1 = &scope;
        wgpuDevicePopErrorScope(d->device, callback);
        for (int tries = 0; scope.result == 0 && tries < 1000; tries++)
            wgpuDevicePoll(d->device, true, nullptr);
        passed = scope.result == 1;
        scope_message = std::move(scope.message);
    }
    if (module)
        wgpuShaderModuleRelease(module);
    if (pipeline_layout)
        wgpuPipelineLayoutRelease(pipeline_layout);
    if (!passed || !pipeline) {
        if (pipeline)
            wgpuComputePipelineRelease(pipeline);
        if (layout)
            wgpuBindGroupLayoutRelease(layout);
        d->errors.fetch_add(1);
        if (!scope_message.empty())
            zlog_write(log_channel(), ZLOG_ERROR, "%s: %s", entry, scope_message.c_str());
        zlog_write(log_channel(), ZLOG_ERROR, "the image compute pass %s cannot be made on this device", entry);
        return nullptr;
    }
    if (!d->image_uniforms)
        d->image_uniforms =
            make_buffer(d, static_cast<uint64_t>(kImageUniformSlots) * kUniformStride,
                        WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    ZrGpuImageCompute *p = new ZrGpuImageCompute();
    p->pipeline = pipeline;
    p->layout = layout;
    p->input_count = texture_count;
    for (int i = 0; i < texture_count; i++)
        p->inputs[i] = textures[i];
    p->timed = timed_kind >= 0 && timed_kind < ZR_GPU_TIMED_KINDS ? timed_kind : ZR_GPU_TIMED_FLAT;
    d->image_programs_made.fetch_add(1, std::memory_order_relaxed);
    return p;
}

int zr_gpu_image_program_count(ZrGpuDevice *d) {
    return d ? d->image_programs_made.load(std::memory_order_relaxed) : 0;
}

void zr_gpu_image_compute_destroy(ZrGpuDevice *d, ZrGpuImageCompute *p) {
    if (!p)
        return;
    if (d) {
        if (!d->commands.empty()) {
            end_open_pass(d);
            flush_work(d);
        }
        for (auto &entry : d->image_groups) {
            if (entry.program == p) {
                if (entry.group)
                    wgpuBindGroupRelease(entry.group);
                entry = {};
            }
        }
    }
    if (p->pipeline)
        wgpuComputePipelineRelease(p->pipeline);
    if (p->layout)
        wgpuBindGroupLayoutRelease(p->layout);
    delete p;
}

bool zr_gpu_image_compute_dispatch(ZrGpuDevice *d, ZrGpuImageCompute *p, ZrGpuTexture *const *textures,
                                   const void *uniform, int bytes, uint32_t gx, uint32_t gy, uint32_t gz) {
    if (!d || !p || bytes < 0 || bytes > ZR_GPU_IMAGE_UNIFORM_BYTES || gx == 0 || gy == 0 || gz == 0)
        return false;
    auto image_view = [](ZrGpuTexture *t, int kind) -> WGPUTextureView {
        if (!t)
            return nullptr;
        if (kind == ZR_GPU_IMAGE_DEPTH)
            return t->depth_view;
        if (kind == ZR_GPU_IMAGE_SRGB) {
            if (WGPUTextureView sv_view = srgb_view_of(t))
                return sv_view;
            return t->format == ZR_GPU_FORMAT_RGBA16F ? t->view : nullptr;
        }
        return t->view;
    };
    for (int i = 0; i < p->input_count; i++) {
        ZrGpuTexture *t = textures ? textures[i] : nullptr;
        if (!image_view(t, p->inputs[i]))
            return false;
    }
    end_open_pass(d);
    if (d->image_batch_count >= kImageUniformSlots)
        flush_image_uniforms(d);
    if (d->image_batch_count == 0) {
        d->image_batch_start = d->image_next;
        d->image_uniform_staging.clear();
    }
    const uint64_t offset = static_cast<uint64_t>(d->image_next) * kUniformStride;
    d->image_next = (d->image_next + 1) % kImageUniformSlots;
    const size_t at = d->image_uniform_staging.size();
    d->image_uniform_staging.resize(at + kUniformStride, 0);
    if (uniform && bytes > 0)
        std::memcpy(d->image_uniform_staging.data() + at, uniform, static_cast<size_t>(bytes));
    d->image_batch_count++;
    const uint64_t group_hash = image_group_hash(p, textures, p->input_count);
    WGPUBindGroup group = image_group_find(d, p, textures, p->input_count, group_hash);
    if (!group) {
        WGPUBindGroupEntry entries[2 + ZR_GPU_IMAGE_INPUTS];
        for (WGPUBindGroupEntry &e : entries)
            e = WGPU_BIND_GROUP_ENTRY_INIT;
        entries[0].binding = 0;
        entries[0].buffer = d->image_uniforms;
        entries[0].offset = 0;
        entries[0].size = ZR_GPU_IMAGE_UNIFORM_BYTES;
        entries[1].binding = 1;
        entries[1].sampler = d->samplers[ZR_SAMPLER_LINEAR | ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V];
        for (int i = 0; i < p->input_count; i++) {
            ZrGpuTexture *t = textures[i];
            entries[2 + i].binding = static_cast<uint32_t>(2 + i);
            entries[2 + i].textureView = image_view(t, p->inputs[i]);
        }
        WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        group_desc.layout = p->layout;
        group_desc.entryCount = static_cast<size_t>(2 + p->input_count);
        group_desc.entries = entries;
        group = wgpuDeviceCreateBindGroup(d->device, &group_desc);
        if (!group)
            return false;
        image_group_insert(d, p, textures, p->input_count, group_hash, group);
    }
    wgpuBindGroupAddRef(group);
    Cmd cmd;
    cmd.type = CmdType::ImageCompute;
    cmd.compute = p->pipeline;
    cmd.group = group;
    cmd.uniform = static_cast<uint32_t>(offset);
    cmd.groups[0] = gx;
    cmd.groups[1] = gy;
    cmd.groups[2] = gz;
    cmd.timing = p->timed;
    d->commands.push_back(cmd);
    return true;
}

bool zr_gpu_pipeline_valid(const ZrGpuPipeline *p) {
    return p && p->pipeline;
}

void zr_gpu_flush(ZrGpuDevice *d) {
    flush_work(d, true);
    publish_stats(d);
    end_frame(d);
}

void zr_gpu_flush_uploads(ZrGpuDevice *d, bool wait_previous) {
    if (!d || !d->pending_writes || !d->commands.empty())
        return;
    if (wait_previous && d->has_pending_upload) {
        ZpPerfWait wait;
        wgpuDevicePoll(d->device, true, &d->pending_upload_submission);
        d->has_pending_upload = false;
    }
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
    submit(d, encoder);
    d->pending_upload_submission = d->last_submission;
    d->has_pending_upload = true;
    d->submitted = false;
}

void zr_gpu_set_phase_timing(bool on) {
    g_phase_timing.store(on, std::memory_order_relaxed);
}

void zr_gpu_set_pass_timing(uint32_t every_n_frames) {
    g_pass_timing_every.store(every_n_frames, std::memory_order_relaxed);
    g_pass_timing_state.store(every_n_frames != 0 ? 1 : 0, std::memory_order_relaxed);
}

int zr_gpu_pass_timing_state(void) {
    return g_pass_timing_state.load(std::memory_order_relaxed);
}

void zr_gpu_phase_ns(uint64_t out[ZR_GPU_PHASES]) {
    for (int i = 0; i < ZR_GPU_PHASES; i++)
        out[i] = g_phase_ns[i].load();
}

void zr_gpu_last_stats(ZrGpuStats *out) {
    std::lock_guard<std::mutex> lock(last_stats.mutex);
    *out = last_stats.stats;
}

namespace {
void on_map(WGPUMapAsyncStatus status, WGPUStringView, void *user, void *) {
    *static_cast<int *>(user) = status == WGPUMapAsyncStatus_Success ? 1 : -1;
}
} // namespace

int zr_gpu_read(ZrGpuDevice *d, ZrGpuTexture *from, int x, int y, int width, int height, void *rgba_out) {
    if (from->format != ZR_GPU_FORMAT_RGBA8)
        return Z_ERROR_RANGE;
    return zr_gpu_read_raw(d, from, x, y, width, height, rgba_out);
}

int zr_gpu_read_raw(ZrGpuDevice *d, ZrGpuTexture *from, int x, int y, int width, int height, void *rgba_out) {
    if (!d || !from || !rgba_out || x < 0 || y < 0 || width <= 0 || height <= 0 || x + width > from->width ||
        y + height > from->height || from->format == ZR_GPU_FORMAT_DEPTH24_STENCIL8 ||
        bc_block_bytes(from->format) != 0)
        return Z_ERROR_RANGE;
    end_open_pass(d);
    const uint32_t pixel_bytes = static_cast<uint32_t>(zr_gpu_format_bytes(from->format));
    const uint32_t row_bytes = (static_cast<uint32_t>(width) * pixel_bytes + 255) & ~255u;
    const uint64_t size = static_cast<uint64_t>(row_bytes) * static_cast<uint32_t>(height);
    WGPUBuffer staging = make_buffer(d, size, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
    encode_commands(d, encoder);
    WGPUTexelCopyTextureInfo source = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    source.texture = from->texture;
    source.origin = {static_cast<uint32_t>(x), static_cast<uint32_t>(y), 0};
    WGPUTexelCopyBufferInfo destination = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    destination.buffer = staging;
    destination.layout.bytesPerRow = row_bytes;
    destination.layout.rowsPerImage = static_cast<uint32_t>(height);
    WGPUExtent3D extent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
    wgpuCommandEncoderCopyTextureToBuffer(encoder, &source, &destination, &extent);
    submit(d, encoder);

    int mapped = 0;
    WGPUBufferMapCallbackInfo callback = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    callback.mode = WGPUCallbackMode_AllowSpontaneous;
    callback.callback = on_map;
    callback.userdata1 = &mapped;
    wgpuBufferMapAsync(staging, WGPUMapMode_Read, 0, size, callback);
    for (int tries = 0; mapped == 0 && tries < 10000; tries++)
        wgpuDevicePoll(d->device, true, nullptr);
    int result = Z_ERROR_IO;
    if (mapped == 1) {
        const uint8_t *data = static_cast<const uint8_t *>(wgpuBufferGetConstMappedRange(staging, 0, size));
        if (data) {
            for (int row = 0; row < height; row++)
                std::memcpy(static_cast<uint8_t *>(rgba_out) +
                                static_cast<size_t>(row) * static_cast<size_t>(width) * pixel_bytes,
                            data + static_cast<size_t>(row) * row_bytes, static_cast<size_t>(width) * pixel_bytes);
            result = Z_OK;
        }
        wgpuBufferUnmap(staging);
    }
    wgpuBufferDestroy(staging);
    wgpuBufferRelease(staging);
    return result;
}

namespace {

float half_to_float(uint16_t h) {
    const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    const uint32_t exp = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x3FFu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant != 0) {
            uint32_t m = mant;
            int e = -14;
            while ((m & 0x400u) == 0) {
                m <<= 1;
                e--;
            }
            m &= 0x3FFu;
            bits = sign | (static_cast<uint32_t>(e + 127) << 23) | (m << 13);
        } else {
            bits = sign;
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

uint8_t linear_to_srgb_u8(float lin) {
    if (!(lin > 0.0f))
        return 0;
    if (lin >= 1.0f)
        return 255;
    const float s = lin <= 0.0031308f ? lin * 12.92f : 1.055f * std::pow(lin, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(std::lround(std::clamp(s, 0.0f, 1.0f) * 255.0f));
}

/* Records the pass that draws the game target and the overlay into a view of the window's size. */
void record_present(ZrGpuDevice *d, WGPUCommandEncoder encoder, WGPUTextureView view, ZrGpuTexture *game_target,
                    const ZrGpuPresentDesc *desc) {
    const bool surface_hdr = d->surface_format == WGPUTextureFormat_RGBA16Float;
    const bool surface_10bit = d->surface_format == WGPUTextureFormat_RGB10A2Unorm;
    const float hdr_scale = d->hdr_paper_white / 80.0f;
    const ZrGpuUiList *ui = desc ? desc->ui : nullptr;
    if (ui && ui->command_count > 0) {
        grow_buffer(d, &d->ui_vertex_buffer, &d->ui_vertex_capacity, ui->vertex_count * sizeof(ZrGpuUiVertex),
                    WGPUBufferUsage_Vertex);
        grow_buffer(d, &d->ui_index_buffer, &d->ui_index_capacity, ui->index_count * sizeof(uint32_t),
                    WGPUBufferUsage_Index);
        wgpuQueueWriteBuffer(d->queue, d->ui_vertex_buffer, 0, ui->vertices, ui->vertex_count * sizeof(ZrGpuUiVertex));
        wgpuQueueWriteBuffer(d->queue, d->ui_index_buffer, 0, ui->indices, ui->index_count * sizeof(uint32_t));
        const float window[4] = {static_cast<float>(d->surface_width), static_cast<float>(d->surface_height),
                                 surface_hdr ? 1.0f : 0.0f, hdr_scale};
        wgpuQueueWriteBuffer(d->queue, d->ui_uniform_buffer, 0, window, sizeof(window));
    }

    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = view;
    color.loadOp = WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    color.clearValue = {0, 0, 0, 1};
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &color;
    WGPUPassTimestampWrites times;
    rp.timestampWrites = time_pass(d, ZR_GPU_TIMED_PRESENT, times);
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &rp);
    if (game_target) {
        int x = 0, y = 0, w = d->surface_width, h = d->surface_height;
        if (desc && desc->dest_w > 0 && desc->dest_h > 0) {
            x = std::clamp(desc->dest_x, 0, d->surface_width - 1);
            y = std::clamp(desc->dest_y, 0, d->surface_height - 1);
            w = std::clamp(desc->dest_w, 1, d->surface_width - x);
            h = std::clamp(desc->dest_h, 1, d->surface_height - y);
        }
        const int filter = desc ? desc->filter : ZR_PRESENT_NEAREST;
        int sampler = ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V | (filter != ZR_PRESENT_NEAREST ? ZR_SAMPLER_LINEAR : 0);
        int source_w = 0, source_h = 0;
        zr_gpu_texture_size(game_target, &source_w, &source_h);
        const bool downscale = source_w > w || source_h > h;
        WGPUBindGroup present_group = downscale ? srgb_present_group(d, game_target) : nullptr;
        BlitUniform blit = {};
        blit.source_size[0] = static_cast<float>(source_w);
        blit.source_size[1] = static_cast<float>(source_h);
        blit.dest[0] = static_cast<float>(w);
        blit.dest[1] = static_cast<float>(h);
        blit.dest[2] = static_cast<float>(filter);
        blit.dest[3] = present_group ? 1.0f : 0.0f;
        if (desc && desc->blend_lines > 0 && desc->blend_copy > 0.0f) {
            blit.blend[0] = desc->blend_lines;
            blit.blend[1] = std::min(desc->blend_copy, 1.0f);
            blit.blend[3] = desc->blend_line_rows;
        }
        if (desc && desc->dither > 0.0f)
            blit.blend[2] = std::min(desc->dither, 1.0f);
        blit.hdr[0] = surface_hdr ? 2.0f : (surface_10bit ? 1.0f : 0.0f);
        blit.hdr[1] = hdr_scale;
        wgpuQueueWriteBuffer(d->queue, d->blit_uniform_buffer, 0, &blit, sizeof(blit));
        wgpuRenderPassEncoderSetPipeline(pass, d->blit_pipeline);
        wgpuRenderPassEncoderSetBindGroup(pass, 0, present_group ? present_group : texture_group(d, game_target, sampler),
                                          0, nullptr);
        wgpuRenderPassEncoderSetBindGroup(pass, 1, d->blit_uniform_group, 0, nullptr);
        wgpuRenderPassEncoderSetViewport(pass, static_cast<float>(x), static_cast<float>(y), static_cast<float>(w),
                                         static_cast<float>(h), 0.0f, 1.0f);
        wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    }
    /* The player's menus go over the picture in passes of their own, and the overlay over them in a
     * pass that keeps what is drawn. */
    const ZrGpuStyledList *styled = desc ? desc->styled : nullptr;
    if (styled && styled->op_count > 0) {
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
        if (!d->styled)
            d->styled = zr_gpu_styled_create(d->device, d->queue);
        zr_gpu_styled_record(d->styled, encoder, view, d->surface_format, d->surface_width, d->surface_height, styled);
        color.loadOp = WGPULoadOp_Load;
        rp.timestampWrites = nullptr;
        pass = wgpuCommandEncoderBeginRenderPass(encoder, &rp);
    } else {
        zr_gpu_styled_rest(d->styled);
    }
    if (ui && ui->command_count > 0) {
        wgpuRenderPassEncoderSetViewport(pass, 0, 0, static_cast<float>(d->surface_width),
                                         static_cast<float>(d->surface_height), 0.0f, 1.0f);
        wgpuRenderPassEncoderSetPipeline(pass, d->ui_pipeline);
        wgpuRenderPassEncoderSetBindGroup(pass, 1, d->ui_uniform_group, 0, nullptr);
        wgpuRenderPassEncoderSetVertexBuffer(pass, 0, d->ui_vertex_buffer, 0, WGPU_WHOLE_SIZE);
        wgpuRenderPassEncoderSetIndexBuffer(pass, d->ui_index_buffer, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
        for (uint32_t i = 0; i < ui->command_count; i++) {
            const ZrGpuUiCommand &c = ui->commands[i];
            int cx = std::clamp(c.clip_x, 0, d->surface_width), cy = std::clamp(c.clip_y, 0, d->surface_height);
            int cw = std::clamp(c.clip_x + c.clip_w, cx, d->surface_width) - cx;
            int ch = std::clamp(c.clip_y + c.clip_h, cy, d->surface_height) - cy;
            if (cw <= 0 || ch <= 0 || c.index_count == 0)
                continue;
            ZrGpuTexture *texture = c.texture ? c.texture : d->white;
            wgpuRenderPassEncoderSetBindGroup(
                pass, 0, texture_group(d, texture, ZR_SAMPLER_LINEAR | ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V), 0,
                nullptr);
            wgpuRenderPassEncoderSetScissorRect(pass, static_cast<uint32_t>(cx), static_cast<uint32_t>(cy),
                                                static_cast<uint32_t>(cw), static_cast<uint32_t>(ch));
            wgpuRenderPassEncoderDrawIndexed(pass, c.index_count, 1, c.first_index, c.base_vertex, 0);
        }
    }
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
}

} // namespace

void zr_gpu_submit_scene(ZrGpuDevice *d) {
    if (!d->surface || !d->surface_configured)
        return;
    end_open_pass(d);
    if (d->commands.empty() && !d->pending_writes)
        return;
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
    {
        PhaseTimer timer(ZR_GPU_PHASE_ENCODE);
        encode_commands(d, encoder);
    }
    submit(d, encoder);
}

int zr_gpu_present(ZrGpuDevice *d, ZrGpuTexture *game_target, const ZrGpuPresentDesc *desc) {
    end_open_pass(d);
    if (!d->surface || !d->surface_configured) {
        zr_gpu_flush(d);
        return Z_ERROR_UNSUPPORTED;
    }
    /* Encode and submit the offscreen scene and post-processing passes before acquiring the
     * window's texture: taking a window picture can wait for the compositor/WSI, and submitting
     * first lets the device run the frame in parallel with that wait instead of sitting idle. */
    if (!d->commands.empty() || d->pending_writes) {
        WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
        {
            PhaseTimer timer(ZR_GPU_PHASE_ENCODE);
            encode_commands(d, encoder);
        }
        submit(d, encoder);
    } else if (!d->timing_decided) {
        const uint32_t every = g_pass_timing_every.load(std::memory_order_relaxed);
        d->timing_this_frame = every > 0 && (d->timing_frame_counter++ % every) == 0;
        d->timing_decided = true;
    }
#if defined(__ANDROID__)
    catch_up(d);
#endif
    WGPUSurfaceTexture frame = WGPU_SURFACE_TEXTURE_INIT;
    {
        PhaseTimer timer(ZR_GPU_PHASE_ACQUIRE);
        wgpuSurfaceGetCurrentTexture(d->surface, &frame);
    }
    WGPUCommandEncoder present_encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
    if (frame.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal &&
        frame.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
        /* The surface changed under the device. The frame's work already ran, the picture is
         * skipped and the surface is set up again. */
        if (frame.texture)
            wgpuTextureRelease(frame.texture);
        timing_frame_end(d, present_encoder);
        submit(d, present_encoder);
        publish_stats(d);
        end_frame(d);
#if defined(__ANDROID__)
        /* The picture was not ready in time (the device is busy) or cannot be seen: the surface is as it was, and
         * the next frame tries again. Otherwise the surface changed, or Android took it away before the program heard
         * of it. Setting up a surface that is gone is an error the graphics library does not come back from: nothing is
         * shown until zr_gpu_resize or zr_gpu_set_window follows, one of which a change of the window brings. */
        if (frame.status != WGPUSurfaceGetCurrentTextureStatus_Timeout &&
            static_cast<int>(frame.status) != static_cast<int>(WGPUSurfaceGetCurrentTextureStatus_Occluded)) {
            zlog_write(log_channel(), ZLOG_INFO, "the window's surface cannot be drawn on (%d): waiting for the window",
                       static_cast<int>(frame.status));
            d->surface_configured = false;
        }
#else
        configure_surface(d);
#endif
        return Z_ERROR_BUSY;
    }
    WGPUTextureView view = wgpuTextureCreateView(frame.texture, nullptr);
    record_present(d, present_encoder, view, game_target, desc);
    timing_frame_end(d, present_encoder);
    submit(d, present_encoder);
    wgpuTextureViewRelease(view);
    publish_stats(d);
    {
        PhaseTimer timer(ZR_GPU_PHASE_PRESENT);
        wgpuSurfacePresent(d->surface);
    }
    wgpuTextureRelease(frame.texture);
    end_frame(d);
    return Z_OK;
}

int zr_gpu_present_read(ZrGpuDevice *d, ZrGpuTexture *game_target, const ZrGpuPresentDesc *desc, int *width,
                        int *height, void *rgba_out) {
    end_open_pass(d);
    if (!d->surface || !d->surface_configured || d->surface_width <= 0 || d->surface_height <= 0)
        return Z_ERROR_UNSUPPORTED;
    const int w = d->surface_width, h = d->surface_height;
    if (width)
        *width = w;
    if (height)
        *height = h;
    if (!rgba_out)
        return Z_OK;
    /* The pass is drawn into a texture of the window's format, which the pipelines are made for. */
    WGPUTextureDescriptor texture_desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    texture_desc.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    texture_desc.dimension = WGPUTextureDimension_2D;
    texture_desc.size = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
    texture_desc.format = d->surface_format;
    texture_desc.mipLevelCount = 1;
    texture_desc.sampleCount = 1;
    WGPUTexture texture = wgpuDeviceCreateTexture(d->device, &texture_desc);
    WGPUTextureView view = wgpuTextureCreateView(texture, nullptr);
    const uint32_t pixel_bytes = d->surface_format == WGPUTextureFormat_RGBA16Float ? 8u : 4u;
    const uint32_t row_bytes = (static_cast<uint32_t>(w) * pixel_bytes + 255u) & ~255u;
    const uint64_t size = static_cast<uint64_t>(row_bytes) * static_cast<uint32_t>(h);
    WGPUBuffer staging = make_buffer(d, size, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
    encode_commands(d, encoder);
    record_present(d, encoder, view, game_target, desc);
    WGPUTexelCopyTextureInfo source = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    source.texture = texture;
    WGPUTexelCopyBufferInfo destination = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    destination.buffer = staging;
    destination.layout.bytesPerRow = row_bytes;
    destination.layout.rowsPerImage = static_cast<uint32_t>(h);
    WGPUExtent3D extent = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
    wgpuCommandEncoderCopyTextureToBuffer(encoder, &source, &destination, &extent);
    submit(d, encoder);

    int mapped = 0;
    WGPUBufferMapCallbackInfo callback = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    callback.mode = WGPUCallbackMode_AllowSpontaneous;
    callback.callback = on_map;
    callback.userdata1 = &mapped;
    wgpuBufferMapAsync(staging, WGPUMapMode_Read, 0, size, callback);
    for (int tries = 0; mapped == 0 && tries < 10000; tries++)
        wgpuDevicePoll(d->device, true, nullptr);
    int result = Z_ERROR_IO;
    if (mapped == 1) {
        const uint8_t *data = static_cast<const uint8_t *>(wgpuBufferGetConstMappedRange(staging, 0, size));
        if (data) {
            if (d->surface_format == WGPUTextureFormat_RGBA16Float) {
                const float inv_scale = d->hdr_paper_white > 0.0f ? (80.0f / d->hdr_paper_white) : 1.0f;
                for (int row = 0; row < h; row++) {
                    const uint8_t *from = data + static_cast<size_t>(row) * row_bytes;
                    uint8_t *to =
                        static_cast<uint8_t *>(rgba_out) + static_cast<size_t>(row) * static_cast<size_t>(w) * 4;
                    for (int x = 0; x < w; x++) {
                        uint16_t px[4];
                        std::memcpy(px, from + static_cast<size_t>(x) * 8, sizeof(px));
                        to[x * 4 + 0] = linear_to_srgb_u8(half_to_float(px[0]) * inv_scale);
                        to[x * 4 + 1] = linear_to_srgb_u8(half_to_float(px[1]) * inv_scale);
                        to[x * 4 + 2] = linear_to_srgb_u8(half_to_float(px[2]) * inv_scale);
                        to[x * 4 + 3] = static_cast<uint8_t>(
                            std::lround(std::clamp(half_to_float(px[3]), 0.0f, 1.0f) * 255.0f));
                    }
                }
            } else if (d->surface_format == WGPUTextureFormat_RGB10A2Unorm) {
                for (int row = 0; row < h; row++) {
                    const uint8_t *from = data + static_cast<size_t>(row) * row_bytes;
                    uint8_t *to =
                        static_cast<uint8_t *>(rgba_out) + static_cast<size_t>(row) * static_cast<size_t>(w) * 4;
                    for (int x = 0; x < w; x++) {
                        uint32_t p = 0;
                        std::memcpy(&p, from + static_cast<size_t>(x) * 4, sizeof(p));
                        to[x * 4 + 0] = static_cast<uint8_t>(((p & 0x3FFu) * 255u + 511u) / 1023u);
                        to[x * 4 + 1] = static_cast<uint8_t>((((p >> 10) & 0x3FFu) * 255u + 511u) / 1023u);
                        to[x * 4 + 2] = static_cast<uint8_t>((((p >> 20) & 0x3FFu) * 255u + 511u) / 1023u);
                        to[x * 4 + 3] = static_cast<uint8_t>(((p >> 30) & 0x3u) * 85u);
                    }
                }
            } else {
                const bool swap = d->surface_format == WGPUTextureFormat_BGRA8Unorm ||
                                  d->surface_format == WGPUTextureFormat_BGRA8UnormSrgb;
                for (int row = 0; row < h; row++) {
                    const uint8_t *from = data + static_cast<size_t>(row) * row_bytes;
                    uint8_t *to =
                        static_cast<uint8_t *>(rgba_out) + static_cast<size_t>(row) * static_cast<size_t>(w) * 4;
                    for (int x = 0; x < w; x++) {
                        to[x * 4 + 0] = from[x * 4 + (swap ? 2 : 0)];
                        to[x * 4 + 1] = from[x * 4 + 1];
                        to[x * 4 + 2] = from[x * 4 + (swap ? 0 : 2)];
                        to[x * 4 + 3] = from[x * 4 + 3];
                    }
                }
            }
            result = Z_OK;
        }
        wgpuBufferUnmap(staging);
    }
    wgpuBufferDestroy(staging);
    wgpuBufferRelease(staging);
    wgpuTextureViewRelease(view);
    wgpuTextureDestroy(texture);
    wgpuTextureRelease(texture);
    return result;
}

/* ---- Compute ---- */

void zr_gpu_compute_caps(ZrGpuDevice *d, ZrGpuComputeCaps *out) {
    *out = d->compute;
}

ZrGpuBuffer *zr_gpu_buffer_create(ZrGpuDevice *d, uint64_t size) {
    if (size == 0 || (size & 3) || size > d->compute.max_buffer_bytes)
        return nullptr;
    ZrGpuBuffer *b = new ZrGpuBuffer();
    b->size = size;
    b->buffer = make_buffer(d, size, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc);
    if (!b->buffer) {
        delete b;
        return nullptr;
    }
    return b;
}

void zr_gpu_buffer_destroy(ZrGpuDevice *d, ZrGpuBuffer *b) {
    if (!b)
        return;
    if (d) {
        std::lock_guard<std::mutex> lock(d->computes_mutex);
        for (ZrGpuCompute *c : d->computes) {
            for (size_t i = 0; i < c->groups.size();) {
                const auto &g = c->groups[i];
                bool uses = false;
                for (WGPUBuffer buf : g.buffers) {
                    if (buf == b->buffer) {
                        uses = true;
                        break;
                    }
                }
                if (uses) {
                    wgpuBindGroupRelease(g.group);
                    c->groups.erase(c->groups.begin() + static_cast<ptrdiff_t>(i));
                } else {
                    i++;
                }
            }
        }
    }
    /* Released, not destroyed: work already submitted may still read it, and the library frees
     * it once that work is done. */
    wgpuBufferRelease(b->buffer);
    delete b;
}

uint64_t zr_gpu_buffer_size(const ZrGpuBuffer *b) {
    return b->size;
}

void zr_gpu_buffer_write(ZrGpuDevice *d, ZrGpuBuffer *b, uint64_t offset, const void *data, uint64_t size) {
    if (size == 0 || offset + size > b->size)
        return;
    d->stats.buffer_write_bytes += size;
    write_buffer(d->queue, b->buffer, offset, data, size);
    d->pending_writes = true;
    /* What the shadow knew of this range is no longer what the buffer holds. */
    if (offset < b->shadow.size())
        b->shadow.resize(offset);
}

namespace {

/* Maps a buffer for reading after the work submitted so far and copies size bytes out. */
int read_mapped(ZrGpuDevice *d, WGPUBuffer staging, uint64_t size, void *out) {
    int mapped = 0;
    WGPUBufferMapCallbackInfo callback = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    callback.mode = WGPUCallbackMode_AllowSpontaneous;
    callback.callback = on_map;
    callback.userdata1 = &mapped;
    wgpuBufferMapAsync(staging, WGPUMapMode_Read, 0, size, callback);
    for (int tries = 0; mapped == 0 && tries < 10000; tries++)
        wgpuDevicePoll(d->device, true, nullptr);
    int result = Z_ERROR_IO;
    if (mapped == 1) {
        const void *data = wgpuBufferGetConstMappedRange(staging, 0, size);
        if (data) {
            std::memcpy(out, data, size);
            result = Z_OK;
        }
        wgpuBufferUnmap(staging);
    }
    return result;
}

} // namespace

int zr_gpu_buffer_read(ZrGpuDevice *d, ZrGpuBuffer *b, uint64_t offset, uint64_t size, void *out) {
    if (size == 0 || (size & 3) || (offset & 3) || offset + size > b->size)
        return Z_ERROR_RANGE;
    end_open_pass(d);
    WGPUBuffer staging = make_buffer(d, size, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
    encode_commands(d, encoder);
    wgpuCommandEncoderCopyBufferToBuffer(encoder, b->buffer, offset, staging, 0, size);
    submit(d, encoder);
    const int result = read_mapped(d, staging, size, out);
    wgpuBufferDestroy(staging);
    wgpuBufferRelease(staging);
    return result;
}

ZrGpuCompute *zr_gpu_compute_create(ZrGpuDevice *d, const char *source, const char *entry) {
    const uint64_t errors = d->errors.load();
    ZrGpuCompute *c = new ZrGpuCompute();
    c->shader = make_shader(d, source, entry);
    WGPUComputePipelineDescriptor desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    desc.label = sv(entry);
    desc.compute.module = c->shader;
    desc.compute.entryPoint = sv(entry);
    if (c->shader)
        c->pipeline = wgpuDeviceCreateComputePipeline(d->device, &desc);
    if (c->pipeline)
        c->layout = wgpuComputePipelineGetBindGroupLayout(c->pipeline, 0);
    if (!c->pipeline || !c->layout || d->errors.load() != errors) {
        zr_gpu_compute_destroy(d, c);
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(d->computes_mutex);
        d->computes.push_back(c);
    }
    return c;
}

void zr_gpu_compute_destroy(ZrGpuDevice *d, ZrGpuCompute *c) {
    if (!c)
        return;
    if (d) {
        std::lock_guard<std::mutex> lock(d->computes_mutex);
        auto it = std::find(d->computes.begin(), d->computes.end(), c);
        if (it != d->computes.end())
            d->computes.erase(it);
    }
    for (auto &g : c->groups) {
        if (g.group)
            wgpuBindGroupRelease(g.group);
    }
    c->groups.clear();
    if (c->layout)
        wgpuBindGroupLayoutRelease(c->layout);
    if (c->pipeline)
        wgpuComputePipelineRelease(c->pipeline);
    if (c->shader)
        wgpuShaderModuleRelease(c->shader);
    delete c;
}

int zr_gpu_compute_run(ZrGpuDevice *d, ZrGpuCompute *c, ZrGpuBuffer *const *buffers, int buffer_count,
                       uint32_t groups_x, uint32_t groups_y, uint32_t groups_z, uint64_t *device_ns) {
    if (device_ns)
        *device_ns = 0;
    if (!c || buffer_count < 0 || static_cast<uint32_t>(buffer_count) > d->compute.max_storage_buffers)
        return Z_ERROR_INVALID_ARGUMENT;
    const uint64_t errors = d->errors.load();
    std::vector<WGPUBindGroupEntry> entries(static_cast<size_t>(buffer_count));
    for (int i = 0; i < buffer_count; i++) {
        WGPUBindGroupEntry &e = entries[static_cast<size_t>(i)];
        e = WGPU_BIND_GROUP_ENTRY_INIT;
        e.binding = static_cast<uint32_t>(i);
        e.buffer = buffers[i]->buffer;
        e.offset = 0;
        e.size = buffers[i]->size;
    }
    WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    group_desc.layout = c->layout;
    group_desc.entryCount = entries.size();
    group_desc.entries = entries.data();
    WGPUBindGroup group = wgpuDeviceCreateBindGroup(d->device, &group_desc);

    const bool timed = device_ns && d->compute.timestamps;
    if (timed && !d->timestamp_set) {
        WGPUQuerySetDescriptor query_desc = WGPU_QUERY_SET_DESCRIPTOR_INIT;
        query_desc.type = WGPUQueryType_Timestamp;
        query_desc.count = 2;
        d->timestamp_set = wgpuDeviceCreateQuerySet(d->device, &query_desc);
        d->timestamp_resolve = make_buffer(d, 16, WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
        d->timestamp_read = make_buffer(d, 16, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    }

    end_open_pass(d);
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
    encode_commands(d, encoder);
    WGPUComputePassDescriptor pass_desc = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    WGPUPassTimestampWrites writes = WGPU_PASS_TIMESTAMP_WRITES_INIT;
    if (timed) {
        writes.querySet = d->timestamp_set;
        writes.beginningOfPassWriteIndex = 0;
        writes.endOfPassWriteIndex = 1;
        pass_desc.timestampWrites = &writes;
    }
    WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(encoder, &pass_desc);
    wgpuComputePassEncoderSetPipeline(pass, c->pipeline);
    wgpuComputePassEncoderSetBindGroup(pass, 0, group, 0, nullptr);
    wgpuComputePassEncoderDispatchWorkgroups(pass, groups_x, groups_y, groups_z);
    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
    if (timed) {
        wgpuCommandEncoderResolveQuerySet(encoder, d->timestamp_set, 0, 2, d->timestamp_resolve, 0);
        wgpuCommandEncoderCopyBufferToBuffer(encoder, d->timestamp_resolve, 0, d->timestamp_read, 0, 16);
    }
    submit(d, encoder);
    wgpuBindGroupRelease(group);
    int result = Z_OK;
    if (timed) {
        uint64_t ticks[2] = {};
        result = read_mapped(d, d->timestamp_read, sizeof(ticks), ticks);
        const double period = wgpuQueueGetTimestampPeriod(d->queue);
        if (result == Z_OK && ticks[1] >= ticks[0])
            *device_ns = static_cast<uint64_t>(static_cast<double>(ticks[1] - ticks[0]) * period);
    } else {
        const WGPUSubmissionIndex index = d->last_submission;
        wgpuDevicePoll(d->device, true, &index);
    }
    return d->errors.load() != errors ? Z_ERROR_GENERIC : result;
}

/* ---- Compute work inside the frames ---- */

ZrGpuBuffer *zr_gpu_buffer_create_for(ZrGpuDevice *d, uint64_t size, int uses) {
    if (size == 0 || (size & 3) || size > d->compute.max_buffer_bytes)
        return nullptr;
    WGPUBufferUsage usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc;
    if (uses & ZR_GPU_BUFFER_VERTEX)
        usage |= WGPUBufferUsage_Vertex;
    if (uses & ZR_GPU_BUFFER_INDEX)
        usage |= WGPUBufferUsage_Index;
    ZrGpuBuffer *b = new ZrGpuBuffer();
    b->size = size;
    b->buffer = make_buffer(d, size, usage);
    if (!b->buffer) {
        delete b;
        return nullptr;
    }
    return b;
}

void zr_gpu_buffer_write_changed(ZrGpuDevice *d, ZrGpuBuffer *b, uint64_t offset, const void *data, uint64_t size) {
    if (size == 0 || offset > b->size || size > b->size - offset)
        return;
    const uint64_t known = b->shadow.size();
    d->stats.storage_bytes += size;
    if (offset > known) {
        /* Leaving an unshadowed gap [known, offset) out of shadow so we never assume it is zero. */
        write_buffer(d->queue, b->buffer, offset, data, size);
        d->pending_writes = true;
        return;
    }
    const uint64_t kBlock = 16 * 1024;
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    if (offset + size > known)
        b->shadow.resize(offset + size);
    uint8_t *shadow = b->shadow.data();
    uint64_t dirty_from = UINT64_MAX;
    for (uint64_t at = 0; at < size; at += kBlock) {
        const uint64_t n = std::min(kBlock, size - at);
        const bool same = offset + at + n <= known && std::memcmp(shadow + offset + at, bytes + at, n) == 0;
        if (same) {
            d->stats.storage_skipped_bytes += n;
            if (dirty_from != UINT64_MAX) {
                write_buffer(d->queue, b->buffer, offset + dirty_from, bytes + dirty_from, at - dirty_from);
                d->pending_writes = true;
                dirty_from = UINT64_MAX;
            }
            continue;
        }
        std::memcpy(shadow + offset + at, bytes + at, n);
        if (dirty_from == UINT64_MAX)
            dirty_from = at;
    }
    if (dirty_from != UINT64_MAX) {
        write_buffer(d->queue, b->buffer, offset + dirty_from, bytes + dirty_from, size - dirty_from);
        d->pending_writes = true;
    }
}

void zr_gpu_buffer_copy_now(ZrGpuDevice *d, ZrGpuBuffer *from, uint64_t from_offset, ZrGpuBuffer *to,
                            uint64_t to_offset, uint64_t size) {
    if (size == 0 || (size & 3) || from_offset + size > from->size || to_offset + size > to->size)
        return;
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(d->device, nullptr);
    wgpuCommandEncoderCopyBufferToBuffer(encoder, from->buffer, from_offset, to->buffer, to_offset, size);
    WGPUCommandBuffer buffer = wgpuCommandEncoderFinish(encoder, nullptr);
    wgpuQueueSubmit(d->queue, 1, &buffer);
    wgpuCommandBufferRelease(buffer);
    wgpuCommandEncoderRelease(encoder);
    if (to_offset < to->shadow.size())
        to->shadow.resize(to_offset);
}

void zr_gpu_compute_record(ZrGpuDevice *d, ZrGpuCompute *c, ZrGpuBuffer *const *buffers, int buffer_count,
                           uint32_t groups_x, uint32_t groups_y, uint32_t groups_z, int timing) {
    if (!c || buffer_count < 0 || static_cast<uint32_t>(buffer_count) > d->compute.max_storage_buffers ||
        groups_x == 0 || groups_y == 0 || groups_z == 0)
        return;
    end_open_pass(d);
    WGPUBindGroup group = nullptr;
    for (auto &entry : c->groups) {
        if (static_cast<int>(entry.buffers.size()) != buffer_count)
            continue;
        bool same = true;
        for (int i = 0; i < buffer_count; i++) {
            if (entry.buffers[static_cast<size_t>(i)] != buffers[i]->buffer ||
                entry.sizes[static_cast<size_t>(i)] != buffers[i]->size) {
                same = false;
                break;
            }
        }
        if (same) {
            entry.used = ++c->group_clock;
            group = entry.group;
            break;
        }
    }
    if (!group) {
        WGPUBindGroupEntry stack_entries[16];
        std::vector<WGPUBindGroupEntry> heap_entries;
        WGPUBindGroupEntry *entries = stack_entries;
        if (buffer_count > 16) {
            heap_entries.resize(static_cast<size_t>(buffer_count));
            entries = heap_entries.data();
        }
        for (int i = 0; i < buffer_count; i++) {
            WGPUBindGroupEntry &e = entries[i];
            e = WGPU_BIND_GROUP_ENTRY_INIT;
            e.binding = static_cast<uint32_t>(i);
            e.buffer = buffers[i]->buffer;
            e.offset = 0;
            e.size = buffers[i]->size;
        }
        WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        group_desc.layout = c->layout;
        group_desc.entryCount = static_cast<size_t>(buffer_count);
        group_desc.entries = entries;
        group = wgpuDeviceCreateBindGroup(d->device, &group_desc);
        if (!group)
            return;
        constexpr size_t kMaxComputeGroups = 16;
        if (c->groups.size() >= kMaxComputeGroups) {
            size_t victim = 0;
            for (size_t i = 1; i < c->groups.size(); i++) {
                if (c->groups[i].used < c->groups[victim].used)
                    victim = i;
            }
            wgpuBindGroupRelease(c->groups[victim].group);
            c->groups.erase(c->groups.begin() + static_cast<ptrdiff_t>(victim));
        }
        ZrGpuCompute::GroupEntry entry;
        entry.group = group;
        entry.used = ++c->group_clock;
        entry.buffers.resize(static_cast<size_t>(buffer_count));
        entry.sizes.resize(static_cast<size_t>(buffer_count));
        for (int i = 0; i < buffer_count; i++) {
            entry.buffers[static_cast<size_t>(i)] = buffers[i]->buffer;
            entry.sizes[static_cast<size_t>(i)] = buffers[i]->size;
        }
        c->groups.push_back(std::move(entry));
    }
    wgpuBindGroupAddRef(group);
    Cmd cmd;
    cmd.type = CmdType::Compute;
    cmd.compute = c->pipeline;
    cmd.group = group;
    cmd.groups[0] = groups_x;
    cmd.groups[1] = groups_y;
    cmd.groups[2] = groups_z;
    cmd.timing = timing;
    d->commands.push_back(cmd);
}

void zr_gpu_draw_indexed_from(ZrGpuDevice *d, ZrGpuPipeline *p, ZrGpuTexture *texture, int sampler,
                              ZrGpuBuffer *vertices, ZrGpuBuffer *indices, uint32_t first_index, uint32_t count,
                              int32_t base_vertex, const ZrGpuDrawParams *params) {
    if (!vertices || !indices || p->reads_surface || p->second)
        return;
    record_draw(d, p, texture, sampler, true, first_index, count, params, vertices->buffer, indices->buffer,
                base_vertex);
}

void zr_gpu_draw_indexed_from_surface(ZrGpuDevice *d, ZrGpuPipeline *p, ZrGpuTexture *texture, int sampler,
                                      ZrGpuBuffer *vertices, ZrGpuBuffer *surface, ZrGpuBuffer *indices,
                                      uint32_t first_index, uint32_t count, int32_t base_vertex,
                                      uint32_t second_first, const ZrGpuDrawParams *params) {
    if (!vertices || !indices || (p->reads_surface && !surface))
        return;
    record_draw(d, p, texture, sampler, true, first_index, count, params, vertices->buffer, indices->buffer,
                base_vertex, p->reads_surface ? surface->buffer : nullptr, p->second ? vertices->buffer : nullptr,
                static_cast<uint64_t>(second_first) * sizeof(ZrGpuVertex));
}

uint64_t zr_gpu_readback_record(ZrGpuDevice *d, ZrGpuBuffer *b, uint64_t offset, uint64_t size) {
    if (!b || size == 0 || (size & 3) || (offset & 3) || offset + size > b->size)
        return 0;
    /* A free slot, or else the one whose bytes came back longest ago and were not taken. */
    int index = -1;
    for (int k = 0; k < kReadbackSlots && index < 0; k++)
        if (d->readback_slots[k].state.load() == 0)
            index = k;
    for (int k = 0; k < kReadbackSlots && index < 0; k++) {
        const int state = d->readback_slots[k].state.load();
        if (state == 2 || state == 3) {
            if (state == 2)
                wgpuBufferUnmap(d->readback_slots[k].buffer);
            index = k;
        }
    }
    if (index < 0)
        return 0;
    ReadbackSlot &slot = d->readback_slots[index];
    if (slot.capacity < size) {
        if (slot.buffer)
            wgpuBufferRelease(slot.buffer);
        uint64_t capacity = std::max<uint64_t>(slot.capacity, 4096);
        while (capacity < size)
            capacity *= 2;
        slot.buffer = make_buffer(d, capacity, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
        slot.capacity = slot.buffer ? capacity : 0;
        if (!slot.buffer) {
            slot.state.store(0);
            slot.ticket = 0;
            return 0;
        }
    }
    end_open_pass(d);
    slot.size = size;
    slot.ticket = ++d->readback_tickets;
    slot.state.store(4);
    Cmd cmd;
    cmd.type = CmdType::Readback;
    cmd.from = b->buffer;
    cmd.from_offset = offset;
    cmd.size = size;
    cmd.slot = index;
    d->commands.push_back(cmd);
    return slot.ticket;
}

int zr_gpu_readback_take(ZrGpuDevice *d, uint64_t ticket, void *out, uint64_t size, int wait) {
    ReadbackSlot *slot = nullptr;
    for (ReadbackSlot &candidate : d->readback_slots)
        if (ticket != 0 && candidate.ticket == ticket && candidate.state.load() != 0)
            slot = &candidate;
    if (!slot)
        return Z_ERROR_NOT_FOUND;
    if (wait) {
        for (int tries = 0; tries < 10000; tries++) {
            const int state = slot->state.load();
            if (state != 1 && state != 5)
                break;
            wgpuDevicePoll(d->device, true, nullptr);
        }
    }
    const int state = slot->state.load();
    if (state == 2) {
        const void *data = wgpuBufferGetConstMappedRange(slot->buffer, 0, slot->size);
        int result = Z_ERROR_IO;
        if (data) {
            std::memcpy(out, data, std::min(size, slot->size));
            result = Z_OK;
        }
        wgpuBufferUnmap(slot->buffer);
        slot->ticket = 0;
        slot->state.store(0);
        return result;
    }
    if (state == 3) {
        slot->ticket = 0;
        slot->state.store(0);
        return Z_ERROR_IO;
    }
    return Z_ERROR_BUSY;
}

/* The format of the shadow maps' depths. 16 bits hold a cascade's depth in steps far below the bias of its texels, and a
 * phone, which draws and reads them in the memory it shares with everything else, moves half as much. */
static WGPUTextureFormat shadow_depth_format() {
    static const bool small = zr_phone_way("ZOHAR_SHADOW_DEPTH16");
    return small ? WGPUTextureFormat_Depth16Unorm : WGPUTextureFormat_Depth32Float;
}

/* ---- Shadow maps ---- */

namespace {

/* The texels of a tile of a shadow map's layer along a side (SHADOW_TILE of shadow_tiles.wgsl). */
const int kShadowTile = 8;

ZrGpuShadowMap *shadow_map_make(ZrGpuDevice *d, int size, int layers, bool wide_owners) {
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {static_cast<uint32_t>(size), static_cast<uint32_t>(size), static_cast<uint32_t>(layers)};
    desc.format = shadow_depth_format();
    desc.mipLevelCount = 1;
    desc.sampleCount = 1;
    desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment;
    WGPUTexture texture = wgpuDeviceCreateTexture(d->device, &desc);
    if (!texture)
        return nullptr;
    ZrGpuShadowMap *map = new ZrGpuShadowMap();
    map->texture = texture;
    map->size = size;
    map->layers = layers;
    map->wide_owners = wide_owners;
    WGPUTextureViewDescriptor view = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    view.dimension = WGPUTextureViewDimension_2DArray;
    view.arrayLayerCount = static_cast<uint32_t>(layers);
    view.mipLevelCount = 1;
    map->array_view = wgpuTextureCreateView(texture, &view);
    desc.format = wide_owners ? WGPUTextureFormat_R16Uint : WGPUTextureFormat_R8Uint;
    map->owners = wgpuDeviceCreateTexture(d->device, &desc);
    if (!map->owners) {
        zr_gpu_shadow_map_destroy(d, map);
        return nullptr;
    }
    map->owner_array_view = wgpuTextureCreateView(map->owners, &view);
    desc.format = shadow_depth_format();
    map->caster_max_depth = wgpuDeviceCreateTexture(d->device, &desc);
    if (!map->caster_max_depth) {
        zr_gpu_shadow_map_destroy(d, map);
        return nullptr;
    }
    map->caster_max_array_view = wgpuTextureCreateView(map->caster_max_depth, &view);
    map->receiver_depth = wgpuDeviceCreateTexture(d->device, &desc);
    if (!map->receiver_depth) {
        zr_gpu_shadow_map_destroy(d, map);
        return nullptr;
    }
    map->receiver_array_view = wgpuTextureCreateView(map->receiver_depth, &view);
    /* Tiles of 16 texels a side for maps above 2048 so the 3x3 neighborhood covers soft PCF at 4096
     * (softness up to 2.0), and 8 texels a side for 2048 and below. */
    map->tile_size = size > 2048 ? 16 : kShadowTile;
    map->tile_side = (size + map->tile_size - 1) / map->tile_size;
    desc.size = {static_cast<uint32_t>(map->tile_side), static_cast<uint32_t>(map->tile_side),
                 static_cast<uint32_t>(layers)};
    desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_StorageBinding;
    for (int k = 0; k < 2; k++) {
        desc.format = k == 0 ? WGPUTextureFormat_RGBA32Float : WGPUTextureFormat_R32Uint;
        map->tiles[k] = wgpuDeviceCreateTexture(d->device, &desc);
        map->spread[k] = wgpuDeviceCreateTexture(d->device, &desc);
        if (!map->tiles[k] || !map->spread[k]) {
            zr_gpu_shadow_map_destroy(d, map);
            return nullptr;
        }
        map->tiles_array_views[k] = wgpuTextureCreateView(map->tiles[k], &view);
        map->spread_array_views[k] = wgpuTextureCreateView(map->spread[k], &view);
    }
    /* The touched tiles, a layer at a multiple of every backend's storage offset alignment. The
     * tiles' pass (cs_tiles of shadow_tiles.wgsl) finds the layers at the same stride. */
    const uint64_t touched_bytes = static_cast<uint64_t>(map->tile_side) * map->tile_side * 4;
    map->touched_stride = (touched_bytes + 255) / 256 * 256;
    map->touched = make_buffer(d, map->touched_stride * static_cast<uint64_t>(layers),
                               WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
    if (!map->touched) {
        zr_gpu_shadow_map_destroy(d, map);
        return nullptr;
    }
    for (int k = 0; k < layers; k++) {
        view.dimension = WGPUTextureViewDimension_2D;
        view.baseArrayLayer = static_cast<uint32_t>(k);
        view.arrayLayerCount = 1;
        map->layer_views.push_back(wgpuTextureCreateView(texture, &view));
        map->owner_layer_views.push_back(wgpuTextureCreateView(map->owners, &view));
        map->caster_max_layer_views.push_back(wgpuTextureCreateView(map->caster_max_depth, &view));
        map->receiver_layer_views.push_back(wgpuTextureCreateView(map->receiver_depth, &view));
    }
    return map;
}

/* The program, the group layout and the depth-pass pipelines (tile 8/16 x opaque/alpha). */
bool make_shadow_pipelines(ZrGpuDevice *d) {
    if (d->shadow_pipelines[0][0][0])
        return true;
    if (!d->shadow_shader)
        d->shadow_shader = make_shader(d, zr_gpu_shader_shadow, "shadow");
    WGPUBindGroupLayoutEntry entries[4] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
                                           WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    for (uint32_t k = 0; k < 4; k++) {
        entries[k].binding = k;
        entries[k].visibility = WGPUShaderStage_Vertex | (k == 0 ? WGPUShaderStage_Fragment : WGPUShaderStage_None);
        entries[k].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
    }
    WGPUBindGroupLayoutDescriptor layout_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    layout_desc.entryCount = 4;
    layout_desc.entries = entries;
    d->shadow_layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);
    WGPUBindGroupLayoutEntry touched = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    touched.binding = 0;
    touched.visibility = WGPUShaderStage_Fragment;
    touched.buffer.type = WGPUBufferBindingType_Storage;
    layout_desc.entryCount = 1;
    layout_desc.entries = &touched;
    d->shadow_touched_layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);
    WGPUBindGroupLayout groups[3] = {d->shadow_layout, d->texture_layout, d->shadow_touched_layout};
    WGPUPipelineLayoutDescriptor pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pl.bindGroupLayoutCount = 3;
    pl.bindGroupLayouts = groups;
    d->shadow_pipeline_layout = wgpuDeviceCreatePipelineLayout(d->device, &pl);

    WGPUVertexAttribute attributes[4] = {WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
                                         WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT};
    const WGPUVertexFormat formats[4] = {WGPUVertexFormat_Float32x3, WGPUVertexFormat_Float32x2,
                                         WGPUVertexFormat_Uint8x4, WGPUVertexFormat_Float32x4};
    const uint64_t offsets[4] = {offsetof(ZrGpuShadowVertex, position), offsetof(ZrGpuShadowVertex, s),
                                 offsetof(ZrGpuShadowVertex, joints), offsetof(ZrGpuShadowVertex, weights)};
    for (uint32_t k = 0; k < 4; k++) {
        attributes[k].format = formats[k];
        attributes[k].offset = offsets[k];
        attributes[k].shaderLocation = k;
    }
    WGPUVertexBufferLayout vertex_layout = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    vertex_layout.stepMode = WGPUVertexStepMode_Vertex;
    vertex_layout.arrayStride = sizeof(ZrGpuShadowVertex);
    vertex_layout.attributeCount = 4;
    vertex_layout.attributes = attributes;

    WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
    depth.format = shadow_depth_format();
    depth.depthWriteEnabled = WGPUOptionalBool_True;
    depth.depthCompare = WGPUCompareFunction_Less;
    /* The slope of a surface seen at a grazing angle from the light pushes its depth away, so that
     * it does not shadow itself between the texels' samples. */
    depth.depthBiasSlopeScale = 2.0f;
    /* A depth of 16 bits is rounded: one step more, so that a surface does not shadow itself where a caster far above
     * makes the steps long. */
    if (shadow_depth_format() == WGPUTextureFormat_Depth16Unorm)
        depth.depthBias = 1;
    /* The fragment stages write the caster's owner (the alpha test's discards first). */
    WGPUColorTargetState owner = WGPU_COLOR_TARGET_STATE_INIT;
    owner.format = WGPUTextureFormat_R16Uint;
    owner.writeMask = WGPUColorWriteMask_All;
    static const char *const kShadowEntry[2][2] = {
        {"fs_shadow", "fs_shadow_alpha"},
        {"fs_shadow_16", "fs_shadow_alpha_16"},
    };
    for (int w = 0; w < 2; w++) {
        owner.format = w ? WGPUTextureFormat_R16Uint : WGPUTextureFormat_R8Uint;
        for (int t = 0; t < 2; t++) {
            for (int k = 0; k < 2; k++) {
                WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
                fragment.module = d->shadow_shader;
                fragment.entryPoint = sv(kShadowEntry[t][k]);
                fragment.targetCount = 1;
                fragment.targets = &owner;
                WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
                pd.layout = d->shadow_pipeline_layout;
                pd.vertex.module = d->shadow_shader;
                pd.vertex.entryPoint = sv("vs_shadow");
                pd.vertex.bufferCount = 1;
                pd.vertex.buffers = &vertex_layout;
                pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
                pd.primitive.cullMode = WGPUCullMode_None;
                pd.depthStencil = &depth;
                pd.fragment = &fragment;
                d->shadow_pipelines[w][t][k] = wgpuDeviceCreateRenderPipeline(d->device, &pd);
            }
        }
    }

    /* Farthest-caster depth-only pipelines (GREATER compare) for receiver peel. */
    {
        WGPUBindGroupLayout max_groups[2] = {d->shadow_layout, d->texture_layout};
        WGPUPipelineLayoutDescriptor max_pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
        max_pl.bindGroupLayoutCount = 2;
        max_pl.bindGroupLayouts = max_groups;
        d->shadow_max_pipeline_layout = wgpuDeviceCreatePipelineLayout(d->device, &max_pl);
        WGPUDepthStencilState max_depth = WGPU_DEPTH_STENCIL_STATE_INIT;
        max_depth.format = shadow_depth_format();
        max_depth.depthWriteEnabled = WGPUOptionalBool_True;
        max_depth.depthCompare = WGPUCompareFunction_Greater;
        for (int k = 0; k < 2; k++) {
            WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
            fragment.module = d->shadow_shader;
            fragment.entryPoint = sv("fs_shadow_max_alpha");
            fragment.targetCount = 0;
            fragment.targets = nullptr;
            WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
            pd.layout = d->shadow_max_pipeline_layout;
            pd.vertex.module = d->shadow_shader;
            pd.vertex.entryPoint = sv("vs_shadow");
            pd.vertex.bufferCount = 1;
            pd.vertex.buffers = &vertex_layout;
            pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
            pd.primitive.cullMode = WGPUCullMode_None;
            pd.depthStencil = &max_depth;
            pd.fragment = k ? &fragment : nullptr;
            d->shadow_max_pipelines[k] = wgpuDeviceCreateRenderPipeline(d->device, &pd);
        }
    }

    /* First-static-receiver depth-peel pipelines (tile 8/16 x opaque/alpha, depth-only). */
    if (!d->shadow_receiver_shader)
        d->shadow_receiver_shader = make_shader(d, zr_gpu_shader_shadow_receiver, "shadow receiver");
    {
        WGPUBindGroupLayoutEntry re[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
        re[0].binding = 0;
        re[0].visibility = WGPUShaderStage_Fragment;
        re[0].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
        re[0].texture.viewDimension = WGPUTextureViewDimension_2DArray;
        re[1].binding = 1;
        re[1].visibility = WGPUShaderStage_Fragment;
        re[1].texture.sampleType = WGPUTextureSampleType_Depth;
        re[1].texture.viewDimension = WGPUTextureViewDimension_2DArray;
        layout_desc.entryCount = 2;
        layout_desc.entries = re;
        d->shadow_receiver_tiles_layout = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);
        WGPUBindGroupLayout rgroups[3] = {d->shadow_layout, d->texture_layout, d->shadow_receiver_tiles_layout};
        pl.bindGroupLayoutCount = 3;
        pl.bindGroupLayouts = rgroups;
        d->shadow_receiver_pipeline_layout = wgpuDeviceCreatePipelineLayout(d->device, &pl);
        static const char *const kReceiverEntry[2][2] = {
            {"fs_shadow_receiver", "fs_shadow_receiver_alpha"},
            {"fs_shadow_receiver_16", "fs_shadow_receiver_alpha_16"},
        };
        for (int t = 0; t < 2; t++) {
            for (int k = 0; k < 2; k++) {
                WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
                fragment.module = d->shadow_receiver_shader;
                fragment.entryPoint = sv(kReceiverEntry[t][k]);
                fragment.targetCount = 0;
                fragment.targets = nullptr;
                WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
                pd.layout = d->shadow_receiver_pipeline_layout;
                pd.vertex.module = d->shadow_receiver_shader;
                pd.vertex.entryPoint = sv("vs_shadow_receiver");
                pd.vertex.bufferCount = 1;
                pd.vertex.buffers = &vertex_layout;
                pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
                pd.primitive.cullMode = WGPUCullMode_None;
                pd.depthStencil = &depth;
                pd.fragment = &fragment;
                d->shadow_receiver_pipelines[t][k] = wgpuDeviceCreateRenderPipeline(d->device, &pd);
            }
        }
    }

    /* The compute passes that keep the nearest/farthest depth, caster ground bounds and owners of
     * each tile across all cascade layers in one compute pass (cs_tiles + cs_spread). */
    d->shadow_tiles_shader = make_shader(d, zr_gpu_shader_shadow_tiles, "shadow tiles");
    {
        WGPUBindGroupLayoutEntry e0[7] = {
            WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
            WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
            WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
        for (uint32_t i = 0; i < 7; i++) {
            e0[i].binding = i;
            e0[i].visibility = WGPUShaderStage_Compute;
        }
        e0[0].texture.viewDimension = WGPUTextureViewDimension_2DArray;
        e0[0].texture.sampleType = WGPUTextureSampleType_Depth;
        e0[1].texture.viewDimension = WGPUTextureViewDimension_2DArray;
        e0[1].texture.sampleType = WGPUTextureSampleType_Uint;
        e0[2].sampler.type = WGPUSamplerBindingType_NonFiltering;
        e0[3].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
        e0[4].buffer.type = WGPUBufferBindingType_Uniform;
        e0[4].buffer.minBindingSize = sizeof(ZrGpuShadowReceive);
        e0[5].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
        e0[5].storageTexture.format = WGPUTextureFormat_RGBA32Float;
        e0[5].storageTexture.viewDimension = WGPUTextureViewDimension_2DArray;
        e0[6].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
        e0[6].storageTexture.format = WGPUTextureFormat_R32Uint;
        e0[6].storageTexture.viewDimension = WGPUTextureViewDimension_2DArray;
        layout_desc.entryCount = 7;
        layout_desc.entries = e0;
        d->shadow_tiles_layouts[0] = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);

        WGPUBindGroupLayoutEntry e1[4] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
                                          WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
        for (uint32_t i = 0; i < 4; i++) {
            e1[i].binding = 7u + i;
            e1[i].visibility = WGPUShaderStage_Compute;
        }
        e1[0].texture.viewDimension = WGPUTextureViewDimension_2DArray;
        e1[0].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
        e1[1].texture.viewDimension = WGPUTextureViewDimension_2DArray;
        e1[1].texture.sampleType = WGPUTextureSampleType_Uint;
        e1[2].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
        e1[2].storageTexture.format = WGPUTextureFormat_RGBA32Float;
        e1[2].storageTexture.viewDimension = WGPUTextureViewDimension_2DArray;
        e1[3].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
        e1[3].storageTexture.format = WGPUTextureFormat_R32Uint;
        e1[3].storageTexture.viewDimension = WGPUTextureViewDimension_2DArray;
        layout_desc.entryCount = 4;
        layout_desc.entries = e1;
        d->shadow_tiles_layouts[1] = wgpuDeviceCreateBindGroupLayout(d->device, &layout_desc);

        static const char *const kTileEntries[2] = {"cs_tiles", "cs_spread"};
        for (int k = 0; k < 2; k++) {
            pl.bindGroupLayoutCount = 1;
            pl.bindGroupLayouts = &d->shadow_tiles_layouts[k];
            d->shadow_tiles_pipeline_layouts[k] = wgpuDeviceCreatePipelineLayout(d->device, &pl);
            WGPUComputePipelineDescriptor cpd = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
            cpd.layout = d->shadow_tiles_pipeline_layouts[k];
            cpd.compute.module = d->shadow_tiles_shader;
            cpd.compute.entryPoint = sv(kTileEntries[k]);
            d->shadow_tiles_pipelines[k] = wgpuDeviceCreateComputePipeline(d->device, &cpd);
        }
    }
    return d->shadow_pipelines[0][0][0] && d->shadow_pipelines[0][0][1] && d->shadow_pipelines[0][1][0] &&
           d->shadow_pipelines[0][1][1] && d->shadow_pipelines[1][0][0] && d->shadow_pipelines[1][0][1] &&
           d->shadow_pipelines[1][1][0] && d->shadow_pipelines[1][1][1] && d->shadow_max_pipelines[0] &&
           d->shadow_max_pipelines[1] && d->shadow_receiver_pipelines[0][0] &&
           d->shadow_receiver_pipelines[0][1] && d->shadow_receiver_pipelines[1][0] &&
           d->shadow_receiver_pipelines[1][1] && d->shadow_tiles_pipelines[0] && d->shadow_tiles_pipelines[1];
}

void put_bytes(std::vector<uint8_t> &out, const void *data, size_t bytes) {
    const uint8_t *p = static_cast<const uint8_t *>(data);
    if (bytes == 0)
        out.clear();
    else
        out.assign(p, p + bytes);
}

} // namespace

bool zr_gpu_shadows_supported(ZrGpuDevice *d) {
    if (d->shadow_support != 0)
        return d->shadow_support > 0;
    d->shadow_support = -1;
    if (!zr_gpu_lighting_supported(d))
        return false;
    wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_Validation);
    bool made = make_shadow_pipelines(d);
    make_lighting_layouts(d);
    made = made && d->shadow_blank;
    if (!scope_passed(d) || !made) {
        zlog_write(log_channel(), ZLOG_WARN, "shadow maps cannot be drawn on this device");
        return false;
    }
    d->shadow_support = 1;
    return true;
}

ZrGpuShadowMap *zr_gpu_shadow_map_create_for(ZrGpuDevice *d, int size, int layers, bool wide_owners) {
    if (size <= 0 || layers <= 0 || layers > ZR_GPU_SHADOW_CASCADES ||
        static_cast<uint32_t>(size) > d->info.max_texture_size)
        return nullptr;
    wgpuDevicePushErrorScope(d->device, WGPUErrorFilter_OutOfMemory);
    ZrGpuShadowMap *map = shadow_map_make(d, size, layers, wide_owners);
    if (!scope_passed(d)) {
        zr_gpu_shadow_map_destroy(d, map);
        return nullptr;
    }
    return map;
}

ZrGpuShadowMap *zr_gpu_shadow_map_create(ZrGpuDevice *d, int size, int layers) {
    return zr_gpu_shadow_map_create_for(d, size, layers, false);
}

void zr_gpu_shadow_map_destroy(ZrGpuDevice *d, ZrGpuShadowMap *map) {
    if (!map)
        return;
    /* Recorded work may still name the map. */
    if (!d->commands.empty()) {
        end_open_pass(d);
        flush_work(d);
    }
    if (d->lighting_group_map == map && d->lighting_group) {
        wgpuBindGroupRelease(d->lighting_group);
        d->lighting_group = nullptr;
        d->lighting_group_map = nullptr;
    }
    if (d->shadow_map == map)
        d->shadow_map = nullptr;
    for (WGPUTextureView view : map->layer_views)
        wgpuTextureViewRelease(view);
    for (WGPUTextureView view : map->owner_layer_views)
        wgpuTextureViewRelease(view);
    for (WGPUTextureView view : map->caster_max_layer_views)
        wgpuTextureViewRelease(view);
    for (WGPUTextureView view : map->receiver_layer_views)
        wgpuTextureViewRelease(view);
    if (map->receiver_tiles_group)
        wgpuBindGroupRelease(map->receiver_tiles_group);
    for (int k = 0; k < 2; k++) {
        if (map->tiles_array_views[k])
            wgpuTextureViewRelease(map->tiles_array_views[k]);
        if (map->spread_array_views[k])
            wgpuTextureViewRelease(map->spread_array_views[k]);
        for (WGPUTexture texture : {map->tiles[k], map->spread[k]}) {
            if (texture)
                wgpuTextureRelease(texture);
        }
    }
    if (map->tile_group)
        wgpuBindGroupRelease(map->tile_group);
    if (map->spread_group)
        wgpuBindGroupRelease(map->spread_group);
    for (WGPUBindGroup group : map->touched_groups)
        if (group)
            wgpuBindGroupRelease(group);
    if (map->touched)
        wgpuBufferRelease(map->touched);
    if (map->array_view)
        wgpuTextureViewRelease(map->array_view);
    if (map->owner_array_view)
        wgpuTextureViewRelease(map->owner_array_view);
    if (map->caster_max_array_view)
        wgpuTextureViewRelease(map->caster_max_array_view);
    if (map->receiver_array_view)
        wgpuTextureViewRelease(map->receiver_array_view);
    wgpuTextureRelease(map->texture);
    if (map->owners)
        wgpuTextureRelease(map->owners);
    if (map->caster_max_depth)
        wgpuTextureRelease(map->caster_max_depth);
    if (map->receiver_depth)
        wgpuTextureRelease(map->receiver_depth);
    delete map;
}

uint64_t zr_gpu_shadow_map_bytes(const ZrGpuShadowMap *map) {
    /* Three depths, and the owner's number of one or two bytes. */
    const uint64_t depths = shadow_depth_format() == WGPUTextureFormat_Depth16Unorm ? 6 : 12;
    return map ? (static_cast<uint64_t>(map->size) * map->size * (depths + (map->wide_owners ? 2 : 1)) +
                  static_cast<uint64_t>(map->tile_side) * map->tile_side * 40 + map->touched_stride) *
                     map->layers
               : 0;
}

void zr_gpu_shadow_casters(ZrGpuDevice *d, const float *cascades, uint32_t cascade_count, const ZrGpuShadowItem *items,
                           uint32_t item_count, const float *bones, uint32_t bone_count, const ZrGpuShadowDraw *draws,
                           uint32_t draw_count) {
    static_assert(sizeof(ZrGpuShadowItem) == 96 && sizeof(ZrGpuShadowDraw) == 48, "the layouts of shadow.wgsl");
    static_assert(sizeof(ZrGpuShadowVertex) == 40, "the vertex layout of the shadow pipelines");
    put_bytes(d->shadow_data[0], draws, draw_count * sizeof(ZrGpuShadowDraw));
    put_bytes(d->shadow_data[1], items, item_count * sizeof(ZrGpuShadowItem));
    put_bytes(d->shadow_data[2], bones, bone_count * 16 * sizeof(float));
    put_bytes(d->shadow_data[3], cascades, cascade_count * 16 * sizeof(float));
}

void zr_gpu_shadow_pass_begin(ZrGpuDevice *d, ZrGpuShadowMap *map, int layer) {
    end_open_pass(d);
    if (!map || layer < 0 || layer >= map->layers || !make_shadow_pipelines(d))
        return;
    map->touched_groups.resize(static_cast<size_t>(map->layers), nullptr);
    WGPUBindGroup &touched = map->touched_groups[static_cast<size_t>(layer)];
    if (!touched) {
        WGPUBindGroupEntry entry = WGPU_BIND_GROUP_ENTRY_INIT;
        entry.binding = 0;
        entry.buffer = map->touched;
        entry.offset = map->touched_stride * static_cast<uint64_t>(layer);
        entry.size = static_cast<uint64_t>(map->tile_side) * map->tile_side * 4;
        WGPUBindGroupDescriptor group_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        group_desc.layout = d->shadow_touched_layout;
        group_desc.entryCount = 1;
        group_desc.entries = &entry;
        touched = wgpuDeviceCreateBindGroup(d->device, &group_desc);
    }
    Cmd cmd;
    cmd.type = CmdType::ShadowPass;
    cmd.shadow_map = map;
    cmd.slot = layer;
    d->commands.push_back(cmd);
    d->in_pass = true;
    d->pass_color = nullptr;
    d->pass_depth = nullptr;
    d->pass_has_depth = true;
    d->pass_depth_read_only = false;
}

void zr_gpu_shadow_draw(ZrGpuDevice *d, ZrGpuBuffer *vertices, ZrGpuBuffer *indices, uint32_t first_index,
                        uint32_t count, int32_t base_vertex, uint32_t draw, ZrGpuTexture *alpha_texture, int sampler) {
    if (!d->in_pass || d->pass_color || d->pass_depth || count == 0 || !vertices || !indices)
        return;
    Cmd cmd;
    cmd.type = CmdType::ShadowDraw;
    cmd.vertex_buffer = vertices->buffer;
    cmd.index_buffer = indices->buffer;
    cmd.first = first_index;
    cmd.count = count;
    cmd.base_vertex = base_vertex;
    cmd.uniform = draw;
    cmd.texture = alpha_texture;
    cmd.sampler = sampler;
    d->stats.draws_recorded++;
    d->commands.push_back(cmd);
}

void zr_gpu_shadow_tiles(ZrGpuDevice *d, ZrGpuShadowMap *map, int layers) {
    end_open_pass(d);
    make_lighting_layouts(d);
    if (!map || !make_shadow_pipelines(d) || !d->shadow_receive_buffer)
        return;
    layers = std::min(layers, map->layers);
    if (layers <= 0)
        return;
    if (!map->tile_group) {
        WGPUBindGroupEntry e[7] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                                   WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                                   WGPU_BIND_GROUP_ENTRY_INIT};
        e[0].binding = 0;
        e[0].textureView = map->array_view;
        e[1].binding = 1;
        e[1].textureView = map->owner_array_view;
        e[2].binding = 2;
        e[2].sampler = d->samplers[ZR_SAMPLER_CLAMP_U | ZR_SAMPLER_CLAMP_V];
        e[3].binding = 3;
        e[3].buffer = map->touched;
        e[3].offset = 0;
        e[3].size = map->touched_stride * static_cast<uint64_t>(map->layers);
        e[4].binding = 4;
        e[4].buffer = d->shadow_receive_buffer;
        e[4].offset = 0;
        e[4].size = sizeof(ZrGpuShadowReceive);
        e[5].binding = 5;
        e[5].textureView = map->tiles_array_views[0];
        e[6].binding = 6;
        e[6].textureView = map->tiles_array_views[1];
        WGPUBindGroupDescriptor gd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        gd.layout = d->shadow_tiles_layouts[0];
        gd.entryCount = 7;
        gd.entries = e;
        map->tile_group = wgpuDeviceCreateBindGroup(d->device, &gd);
    }
    if (!map->spread_group) {
        WGPUBindGroupEntry e[4] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
                                   WGPU_BIND_GROUP_ENTRY_INIT};
        e[0].binding = 7;
        e[0].textureView = map->tiles_array_views[0];
        e[1].binding = 8;
        e[1].textureView = map->tiles_array_views[1];
        e[2].binding = 9;
        e[2].textureView = map->spread_array_views[0];
        e[3].binding = 10;
        e[3].textureView = map->spread_array_views[1];
        WGPUBindGroupDescriptor gd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        gd.layout = d->shadow_tiles_layouts[1];
        gd.entryCount = 4;
        gd.entries = e;
        map->spread_group = wgpuDeviceCreateBindGroup(d->device, &gd);
    }
    Cmd cmd;
    cmd.type = CmdType::ShadowTiles;
    cmd.shadow_map = map;
    cmd.slot = layers;
    d->commands.push_back(cmd);
}

void zr_gpu_shadow_receiver_scissor(ZrGpuDevice *d, const int rect[4]) {
    if (!d->in_pass || d->commands.empty() || d->commands.back().type != CmdType::ShadowReceiverPass)
        return;
    Cmd &cmd = d->commands.back();
    cmd.scissor = true;
    cmd.sx = rect[0];
    cmd.sy = rect[1];
    cmd.sw = rect[2];
    cmd.sh = rect[3];
}

void zr_gpu_shadow_receiver_pass_begin(ZrGpuDevice *d, ZrGpuShadowMap *map, int layer) {
    end_open_pass(d);
    if (!map || layer < 0 || layer >= map->layers || !make_shadow_pipelines(d))
        return;
    if (!map->receiver_tiles_group) {
        WGPUBindGroupEntry e[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
        e[0].binding = 0;
        e[0].textureView = map->spread_array_views[0];
        e[1].binding = 1;
        e[1].textureView = map->caster_max_array_view;
        WGPUBindGroupDescriptor gd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        gd.layout = d->shadow_receiver_tiles_layout;
        gd.entryCount = 2;
        gd.entries = e;
        map->receiver_tiles_group = wgpuDeviceCreateBindGroup(d->device, &gd);
    }
    Cmd cmd;
    cmd.type = CmdType::ShadowReceiverPass;
    cmd.shadow_map = map;
    cmd.slot = layer;
    d->commands.push_back(cmd);
    d->shadow_receiver_layers |= 1u << static_cast<uint32_t>(layer);
    d->in_pass = true;
    d->pass_color = nullptr;
    d->pass_depth = nullptr;
    d->pass_has_depth = true;
    d->pass_depth_read_only = false;
}

void zr_gpu_shadow_receiver_draw(ZrGpuDevice *d, ZrGpuBuffer *vertices, ZrGpuBuffer *indices, uint32_t first_index,
                                 uint32_t count, int32_t base_vertex, uint32_t draw, ZrGpuTexture *alpha_texture,
                                 int sampler) {
    if (!d->in_pass || d->pass_color || d->pass_depth || count == 0 || !vertices || !indices)
        return;
    Cmd cmd;
    cmd.type = CmdType::ShadowReceiverDraw;
    cmd.vertex_buffer = vertices->buffer;
    cmd.index_buffer = indices->buffer;
    cmd.first = first_index;
    cmd.count = count;
    cmd.base_vertex = base_vertex;
    cmd.uniform = draw;
    cmd.texture = alpha_texture;
    cmd.sampler = sampler;
    d->stats.draws_recorded++;
    d->commands.push_back(cmd);
}

void zr_gpu_shadow_receive(ZrGpuDevice *d, ZrGpuShadowMap *map, const ZrGpuShadowReceive *receive) {
    d->shadow_map = receive ? map : nullptr;
    d->shadow_receive = receive && map ? *receive : ZrGpuShadowReceive{};
}

void zr_gpu_set_occlusion(ZrGpuDevice *d, ZrGpuTexture *factor, ZrGpuTexture *distance, float k, float c, float cell) {
    if (!d)
        return;
    /* If occluded draws are already recorded with the previous binding, flush them before changing it. */
    if (!d->commands.empty() && d->occluded_recorded) {
        end_open_pass(d);
        flush_work(d);
    }
    if (!factor || !distance || !(cell > 0.0f)) {
        d->occlusion_factor = nullptr;
        d->occlusion_distance = nullptr;
        std::memset(d->occlusion_params, 0, sizeof(d->occlusion_params));
        return;
    }
    d->occlusion_factor = factor;
    d->occlusion_distance = distance;
    d->occlusion_params[0] = k;
    d->occlusion_params[1] = c;
    d->occlusion_params[2] = cell;
    d->occlusion_params[3] = 0.0f;
}

void zr_gpu_set_soft_depth(ZrGpuDevice *d, ZrGpuTexture *depth, float k, float c, float fade_distance) {
    if (!d)
        return;
    if (!d->commands.empty() && d->soft_depth_recorded) {
        end_open_pass(d);
        flush_work(d);
    }
    if (!depth || !depth->depth_view || !(fade_distance > 0.0f)) {
        d->soft_depth = nullptr;
        std::memset(d->soft_depth_params, 0, sizeof(d->soft_depth_params));
        return;
    }
    d->soft_depth = depth;
    d->soft_depth_params[0] = k;
    d->soft_depth_params[1] = c;
    d->soft_depth_params[2] = fade_distance;
    d->soft_depth_params[3] = 0.0f;
}
