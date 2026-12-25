/* Draws the player's menus: the operations RmlUi recorded (ZrGpuStyledList, zr_gpu.h, and zui.h,
 * which records them).
 *
 * The steps follow RmlUi's own OpenGL 3 renderer (RmlUi, MIT, licenses/rmlui): its layers, clip
 * masks, filters and blur. The WebGPU form follows the RmlUi renderer of Aurora (MIT,
 * licenses/aurora): multisampled layers resolved into textures that can be sampled, a clip mask
 * cleared by a covering quad, and the gradient and blur shaders.
 *
 * RmlUi draws into layers: multisampled color textures that share one stencil buffer for the clip
 * masks. A filter works on plain textures that a layer is resolved into first. At the end the base
 * layer is resolved and blended over the target, which holds the picture. RmlUi's coordinates start
 * at the top left like the graphics library's targets and textures, so nothing is flipped. */
#include "zr_gpu_styled.h"

#include <webgpu/wgpu.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kLayerSamples = 4;
constexpr uint32_t kUniformSlot = 768; /* bytes per draw: a multiple of the 256-byte offset alignment */
constexpr WGPUTextureFormat kColorFormat = WGPUTextureFormat_RGBA8Unorm;
constexpr WGPUTextureFormat kStencilFormat = WGPUTextureFormat_Stencil8;
/* A target that this many lists did not use is freed. Most lists need one layer: the others are for a
 * shadow that is made once, and for filters. */
constexpr uint64_t kTargetKept = 30;
constexpr float kPi = 3.14159265358979f;

/* Mirrors struct U of the shader. */
struct Uniforms {
    float transform[16];
    float color_matrix[16];
    float translate[4];
    float dst[4];   /* the quad's corners in clip space: x0, y0 (top left), x1, y1 (bottom right) */
    float uvr[4];   /* the quad's texture coordinates: u0, v0, u1, v1 */
    float texel[4]; /* the blur's step */
    float tc[4];    /* the texture area that may be read: min xy, max zw */
    float color[4];
    float weights[4];
    float grad[4];    /* the gradient's p (xy) and v (zw) */
    float gparams[4]; /* the gradient's function and stop count, the opacity */
    float stop_pos[ZR_STYLED_GRADIENT_STOPS];
    float stop_colors[ZR_STYLED_GRADIENT_STOPS * 4];
};
static_assert(sizeof(Uniforms) <= kUniformSlot, "the uniform slot is too small");

const char kShader[] = R"(
struct U {
    transform: mat4x4f,
    color_matrix: mat4x4f,
    translate: vec4f,
    dst: vec4f,
    uvr: vec4f,
    texel: vec4f,
    tc: vec4f,
    color: vec4f,
    weights: vec4f,
    grad: vec4f,
    gparams: vec4f,
    stop_pos: array<vec4f, 4>,
    stop_colors: array<vec4f, 16>,
};

@group(0) @binding(0) var<uniform> u: U;
@group(0) @binding(1) var samp: sampler;
@group(1) @binding(0) var tex: texture_2d<f32>;
@group(2) @binding(0) var mask_tex: texture_2d<f32>;

struct VOut {
    @builtin(position) pos: vec4f,
    @location(0) color: vec4f,
    @location(1) uv: vec2f,
};

@vertex
fn vs_main(@location(0) p: vec2f, @location(1) c: vec4f, @location(2) t: vec2f) -> VOut {
    var o: VOut;
    o.pos = u.transform * vec4f(p + u.translate.xy, 0.0, 1.0);
    o.color = c;
    o.uv = t;
    return o;
}

@vertex
fn vs_quad(@builtin(vertex_index) i: u32) -> VOut {
    /* The corners are worked out, not looked up in an array by the vertex's number: a driver for Adreno 5xx draws
     * nothing then (wgpu issue 2252). */
    let k = vec2f(select(0.0, 1.0, i == 1u || i == 4u || i == 5u), select(0.0, 1.0, i == 2u || i == 3u || i == 5u));
    var o: VOut;
    o.pos = vec4f(mix(u.dst.xy, u.dst.zw, k), 0.0, 1.0);
    o.uv = mix(u.uvr.xy, u.uvr.zw, k);
    o.color = vec4f(1.0);
    return o;
}

@fragment fn fs_color(in: VOut) -> @location(0) vec4f { return in.color; }
@fragment fn fs_none(in: VOut) -> @location(0) vec4f { return vec4f(0.0); }
@fragment fn fs_texture(in: VOut) -> @location(0) vec4f {
    let t = textureSample(tex, samp, in.uv);
    return in.color * select(t, t.rrrr, u.gparams.w > 0.5);
}
@fragment fn fs_blit(in: VOut) -> @location(0) vec4f { return textureSample(tex, samp, in.uv); }

// A color matrix and an opacity, in premultiplied colors.
@fragment
fn fs_filter(in: VOut) -> @location(0) vec4f {
    let c = textureSample(tex, samp, in.uv);
    let m = (u.color_matrix * c).rgb;
    return vec4f(m, c.a) * u.gparams.z;
}

@fragment
fn fs_mask(in: VOut) -> @location(0) vec4f {
    let c = textureSample(tex, samp, in.uv);
    let m = textureSample(mask_tex, samp, in.uv).a;
    return c * m;
}

@fragment
fn fs_blur(in: VOut) -> @location(0) vec4f {
    var color = vec4f(0.0);
    for (var i = 0; i < 7; i = i + 1) {
        let uv = in.uv - f32(i - 3) * u.texel.xy;
        let inside = step(u.tc.xy, uv) * step(uv, u.tc.zw);
        color += textureSample(tex, samp, uv) * (inside.x * inside.y * u.weights[abs(i - 3)]);
    }
    return color;
}

@fragment
fn fs_shadow(in: VOut) -> @location(0) vec4f {
    let inside = step(u.tc.xy, in.uv) * step(in.uv, u.tc.zw);
    return textureSample(tex, samp, in.uv).a * inside.x * inside.y * u.color;
}

fn stop_position(i: i32) -> f32 { return u.stop_pos[i / 4][i % 4]; }

@fragment
fn fs_gradient(in: VOut) -> @location(0) vec4f {
    let func = i32(u.gparams.x);
    let num_stops = i32(u.gparams.y);
    let p = u.grad.xy;
    let v = u.grad.zw;
    var t = 0.0;
    if (func == 0 || func == 3) {
        t = dot(v, in.uv - p) / dot(v, v);
    } else if (func == 1 || func == 4) {
        t = length(v * (in.uv - p));
    } else {
        let d = in.uv - p;
        let r = vec2f(v.x * d.x + v.y * d.y, -v.y * d.x + v.x * d.y);
        t = 0.5 + atan2(-r.x, r.y) / (2.0 * 3.14159265);
    }
    if (func >= 3) {
        let t0 = stop_position(0);
        let t1 = stop_position(num_stops - 1);
        let span = t1 - t0;
        t = t0 + (t - t0) - span * floor((t - t0) / span);
    }
    var color = u.stop_colors[0];
    for (var i = 1; i < 16; i = i + 1) {
        if (i < num_stops) {
            color = mix(color, u.stop_colors[i], smoothstep(stop_position(i - 1), stop_position(i), t));
        }
    }
    return in.color * color;
}
)";

enum class Prog : uint8_t { Color, Texture, Gradient, Blit, Filter, Mask, Blur, Shadow, StencilQuad };
enum class Stencil : uint8_t { None, Always, Equal, ClipReplace, ClipIncrement };
enum class Blend : uint8_t { Premultiplied, Replace, NoColor };
enum class Kind : uint8_t { Layer, Postprocess, Target };

struct Rect {
    float x0, y0, x1, y1;
};
struct IRect {
    int x0, y0, x1, y1;
    int width() const { return x1 - x0; }
    int height() const { return y1 - y0; }
};

struct Target {
    WGPUTexture texture = nullptr;
    WGPUTextureView view = nullptr;
    WGPUBindGroup group = nullptr; /* of a target that is sampled */
    uint64_t used = 0;             /* the last list that drew into it */
};

WGPUStringView str(const char *s) {
    return WGPUStringView{s, WGPU_STRLEN};
}

void set4(float out[4], float a, float b, float c, float d) {
    out[0] = a;
    out[1] = b;
    out[2] = c;
    out[3] = d;
}

/* out = a * b, 4 x 4 matrices column by column. */
void multiply(const float a[16], const float b[16], float out[16]) {
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            float sum = 0.0f;
            for (int k = 0; k < 4; k++)
                sum += a[k * 4 + row] * b[col * 4 + k];
            out[col * 4 + row] = sum;
        }
    }
}

void identity(float out[16]) {
    std::memset(out, 0, sizeof(float) * 16);
    out[0] = out[5] = out[10] = out[15] = 1.0f;
}

/* Large blurs are done at a lower resolution (RmlUi's GL3 renderer). */
void sigma_to_parameters(float desired_sigma, int &pass_level, float &sigma) {
    constexpr int kMaxPasses = 10;
    constexpr float kMaxSinglePassSigma = 3.0f;
    const int level = static_cast<int>(desired_sigma * (2.0f / kMaxSinglePassSigma));
    int log2 = 0;
    while (log2 < 31 && (1 << (log2 + 1)) <= level)
        log2++;
    pass_level = std::clamp(level > 0 ? log2 : 0, 0, kMaxPasses);
    sigma = std::clamp(desired_sigma / static_cast<float>(1 << pass_level), 0.0f, kMaxSinglePassSigma);
}

void blur_weights(float out[4], float sigma) {
    float normalization = 0.0f;
    for (int i = 0; i < 4; i++) {
        if (std::fabs(sigma) < 0.1f)
            out[i] = static_cast<float>(i == 0);
        else
            out[i] = std::exp(-static_cast<float>(i * i) / (2.0f * sigma * sigma)) / (std::sqrt(2.0f * kPi) * sigma);
        normalization += (i == 0 ? 1.0f : 2.0f) * out[i];
    }
    for (int i = 0; i < 4; i++)
        out[i] /= normalization;
}

/* Half a texel inside the region, so that bilinear lookups take nothing from outside it. */
void tex_coord_limits(float out[4], IRect region, int width, int height) {
    set4(out, (static_cast<float>(region.x0) + 0.5f) / static_cast<float>(width),
         (static_cast<float>(region.y0) + 0.5f) / static_cast<float>(height),
         (static_cast<float>(region.x1) - 0.5f) / static_cast<float>(width),
         (static_cast<float>(region.y1) - 0.5f) / static_cast<float>(height));
}

} // namespace

struct ZrGpuStyled {
    WGPUDevice device = nullptr;
    WGPUQueue queue = nullptr;
    WGPUShaderModule shader = nullptr;
    WGPUBindGroupLayout common_layout = nullptr, texture_layout = nullptr;
    WGPUPipelineLayout pipeline_layout = nullptr;
    WGPUSampler sampler_repeat = nullptr, sampler_clamp = nullptr;
    std::unordered_map<uint64_t, WGPURenderPipeline> pipelines;
    Target white;

    WGPUBuffer uniforms = nullptr;
    WGPUBindGroup common_repeat = nullptr, common_clamp = nullptr;
    uint32_t uniform_capacity = 0; /* slots */
    std::vector<unsigned char> uniform_data;
    bool uniform_overflow = false;
    WGPUBuffer vertices = nullptr, indices = nullptr;
    uint64_t vertex_capacity = 0, index_capacity = 0;

    /* The targets in use: those of the window, or the small ones that a picture for a texture is drawn in
     * (RmlUi draws a box's shadow once and keeps it). exchange_targets changes between the two. */
    int width = 0, height = 0; /* of the layers and the textures of the filters */
    std::vector<Target> layers;
    Target stencil;
    Target post[4]; /* the primary, secondary and tertiary textures of the filters, and the mask: made when used */
    int other_width = 0, other_height = 0;
    std::vector<Target> other_layers;
    Target other_stencil;
    Target other_post[4];
    uint64_t small_used = 0; /* the last list that drew into the small targets */
    uint64_t list_number = 0;

    /* The recording of one list. */
    WGPUCommandEncoder encoder = nullptr;
    WGPURenderPassEncoder pass = nullptr;
    Kind pass_kind = Kind::Layer;
    int pass_layer = -1;
    int layer_count = 0;
    bool stencil_cleared = false;
    uint32_t stencil_value = 0;
    WGPUTextureFormat target_format = WGPUTextureFormat_Undefined;
    std::unordered_map<WGPUTextureView, WGPUBindGroup> group_of;
    float projection[16];

    WGPURenderPipeline pipeline(Prog prog, Stencil stencil, Blend blend, Kind kind);
    void make_target(Target &t, int w, int h, uint32_t samples, bool sampled, WGPUTextureFormat format);
    void free_target(Target &t);
    void free_targets();
    void exchange_targets();
    void set_projection();
    void push_layer();
    void run(const ZrGpuStyledList &list, uint32_t first, uint32_t end);
    void make_textures(const ZrGpuStyledList &list, std::vector<std::pair<uint32_t, uint32_t>> &parts);
    void ensure_targets(int w, int h);
    Target &post_target(int i);
    void ensure_uniforms(uint32_t draws);
    WGPUBindGroup texture_group(WGPUTextureView view);

    void begin_pass(WGPUTextureView view, Kind kind, bool clear, int stencil_mode, WGPUTextureView resolve = nullptr);
    void end_pass();
    void layer_pass();
    void resolve_layer(int layer, Target &into);
    uint32_t push(const Uniforms &u);
    void scissor(IRect r);
    void draw_triangles(const ZrGpuStyledOp &op, const ZrGpuStyledList &list, Prog prog, WGPUBindGroup texture,
                        Stencil stencil, Blend blend, uint32_t ref, Uniforms &u);
    void draw_quad(Prog prog, Blend blend, Stencil stencil, uint32_t ref, WGPUBindGroup texture, WGPUBindGroup mask,
                   Rect dst, Rect uv, IRect clip, Uniforms &u);
    void filters(const ZrGpuStyledList &list, const ZrGpuStyledOp &op, IRect window);
    void blur(float sigma, Target &source_destination, Target &temp, IRect window);
};

/* ------------------------------------------------------------------------------------------- */
/* Objects */

WGPURenderPipeline ZrGpuStyled::pipeline(Prog prog, Stencil stencil_mode, Blend blend, Kind kind) {
    const WGPUTextureFormat format = kind == Kind::Target ? target_format : kColorFormat;
    const uint64_t key = static_cast<uint64_t>(prog) | (static_cast<uint64_t>(stencil_mode) << 8) |
                         (static_cast<uint64_t>(blend) << 16) | (static_cast<uint64_t>(kind) << 24) |
                         (static_cast<uint64_t>(format) << 32);
    auto it = pipelines.find(key);
    if (it != pipelines.end())
        return it->second;

    const bool triangles = prog == Prog::Color || prog == Prog::Texture || prog == Prog::Gradient;
    static const char *const kFragment[] = {"fs_color", "fs_texture", "fs_gradient", "fs_blit", "fs_filter",
                                            "fs_mask",  "fs_blur",    "fs_shadow",   "fs_none"};

    WGPUVertexAttribute attributes[3] = {WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT,
                                         WGPU_VERTEX_ATTRIBUTE_INIT};
    attributes[0].format = WGPUVertexFormat_Float32x2;
    attributes[0].offset = offsetof(ZrGpuStyledVertex, x);
    attributes[0].shaderLocation = 0;
    attributes[1].format = WGPUVertexFormat_Unorm8x4;
    attributes[1].offset = offsetof(ZrGpuStyledVertex, color);
    attributes[1].shaderLocation = 1;
    attributes[2].format = WGPUVertexFormat_Float32x2;
    attributes[2].offset = offsetof(ZrGpuStyledVertex, u);
    attributes[2].shaderLocation = 2;
    WGPUVertexBufferLayout vertex_layout = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    vertex_layout.stepMode = WGPUVertexStepMode_Vertex;
    vertex_layout.arrayStride = sizeof(ZrGpuStyledVertex);
    vertex_layout.attributeCount = 3;
    vertex_layout.attributes = attributes;

    WGPUBlendState premultiplied = {};
    premultiplied.color = {WGPUBlendOperation_Add, WGPUBlendFactor_One, WGPUBlendFactor_OneMinusSrcAlpha};
    premultiplied.alpha = premultiplied.color;

    WGPUColorTargetState color = WGPU_COLOR_TARGET_STATE_INIT;
    color.format = format;
    color.blend = blend == Blend::Premultiplied ? &premultiplied : nullptr;
    color.writeMask = blend == Blend::NoColor ? WGPUColorWriteMask_None : WGPUColorWriteMask_All;

    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = shader;
    fragment.entryPoint = str(kFragment[static_cast<int>(prog)]);
    fragment.targetCount = 1;
    fragment.targets = &color;

    WGPUDepthStencilState depth_stencil = WGPU_DEPTH_STENCIL_STATE_INIT;
    depth_stencil.format = kStencilFormat;
    depth_stencil.depthWriteEnabled = WGPUOptionalBool_False;
    depth_stencil.depthCompare = WGPUCompareFunction_Always;
    WGPUStencilFaceState face = {WGPUCompareFunction_Always, WGPUStencilOperation_Keep, WGPUStencilOperation_Keep,
                                 WGPUStencilOperation_Keep};
    if (stencil_mode == Stencil::Equal)
        face.compare = WGPUCompareFunction_Equal;
    else if (stencil_mode == Stencil::ClipReplace)
        face.passOp = WGPUStencilOperation_Replace;
    else if (stencil_mode == Stencil::ClipIncrement)
        face.passOp = WGPUStencilOperation_IncrementClamp;
    depth_stencil.stencilFront = face;
    depth_stencil.stencilBack = face;
    depth_stencil.stencilReadMask = 0xff;
    depth_stencil.stencilWriteMask = 0xff;

    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.label = str("player menus");
    desc.layout = pipeline_layout;
    desc.vertex.module = shader;
    desc.vertex.entryPoint = str(triangles ? "vs_main" : "vs_quad");
    desc.vertex.bufferCount = triangles ? 1 : 0;
    desc.vertex.buffers = triangles ? &vertex_layout : nullptr;
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.depthStencil = kind == Kind::Layer ? &depth_stencil : nullptr;
    desc.multisample.count = kind == Kind::Layer ? kLayerSamples : 1;
    desc.fragment = &fragment;
    WGPURenderPipeline made = wgpuDeviceCreateRenderPipeline(device, &desc);
    pipelines[key] = made;
    return made;
}

void ZrGpuStyled::make_target(Target &t, int w, int h, uint32_t samples, bool sampled, WGPUTextureFormat format) {
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.label = str("player menus target");
    desc.usage = WGPUTextureUsage_RenderAttachment;
    if (sampled)
        desc.usage |= WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
    desc.format = format;
    desc.mipLevelCount = 1;
    desc.sampleCount = samples;
    t.texture = wgpuDeviceCreateTexture(device, &desc);
    t.view = wgpuTextureCreateView(t.texture, nullptr);
    if (sampled) {
        WGPUBindGroupEntry entry = WGPU_BIND_GROUP_ENTRY_INIT;
        entry.binding = 0;
        entry.textureView = t.view;
        WGPUBindGroupDescriptor group = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        group.layout = texture_layout;
        group.entryCount = 1;
        group.entries = &entry;
        t.group = wgpuDeviceCreateBindGroup(device, &group);
    }
}

void ZrGpuStyled::free_target(Target &t) {
    if (t.group)
        wgpuBindGroupRelease(t.group);
    if (t.view)
        wgpuTextureViewRelease(t.view);
    if (t.texture)
        wgpuTextureRelease(t.texture);
    t = Target{};
}

void ZrGpuStyled::free_targets() {
    for (Target &layer : layers)
        free_target(layer);
    layers.clear();
    free_target(stencil);
    for (Target &t : post)
        free_target(t);
    width = height = 0;
}

void ZrGpuStyled::exchange_targets() {
    std::swap(width, other_width);
    std::swap(height, other_height);
    std::swap(layers, other_layers);
    std::swap(stencil, other_stencil);
    std::swap(post, other_post);
}

void ZrGpuStyled::ensure_targets(int w, int h) {
    if (w == width && h == height) {
        while (layers.size() > 1 && layers.back().used + kTargetKept < list_number) {
            free_target(layers.back());
            layers.pop_back();
        }
        for (Target &t : post) {
            if (t.texture && t.used + kTargetKept < list_number)
                free_target(t);
        }
        return;
    }
    if (width) {
        /* Given back now: the new ones would otherwise be made beside them, and the library keeps the
         * larger blocks of memory that this takes. */
        free_targets();
        wgpuDevicePoll(device, true, nullptr);
    }
    width = w;
    height = h;
    make_target(stencil, w, h, kLayerSamples, false, kStencilFormat);
}

Target &ZrGpuStyled::post_target(int i) {
    if (!post[i].texture)
        make_target(post[i], width, height, 1, true, kColorFormat);
    post[i].used = list_number;
    return post[i];
}

void ZrGpuStyled::ensure_uniforms(uint32_t draws) {
    /* One buffer for a list's parameters, with room for every draw of the list: a draw without its own would be
     * shown with those of another. When a list ran out of room all the same, the next gets twice as much. */
    uint32_t wanted = std::max<uint32_t>(uniform_overflow ? uniform_capacity * 2 : uniform_capacity, 1024);
    while (wanted < draws)
        wanted *= 2;
    uniform_overflow = false;
    if (wanted == uniform_capacity)
        return;
    if (uniforms) {
        wgpuBindGroupRelease(common_repeat);
        wgpuBindGroupRelease(common_clamp);
        wgpuBufferRelease(uniforms);
    }
    uniform_capacity = wanted;
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.label = str("player menus parameters");
    desc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    desc.size = static_cast<uint64_t>(uniform_capacity) * kUniformSlot;
    uniforms = wgpuDeviceCreateBuffer(device, &desc);
    for (int i = 0; i < 2; i++) {
        WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
        entries[0].binding = 0;
        entries[0].buffer = uniforms;
        entries[0].size = sizeof(Uniforms);
        entries[1].binding = 1;
        entries[1].sampler = i == 0 ? sampler_repeat : sampler_clamp;
        WGPUBindGroupDescriptor group = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        group.layout = common_layout;
        group.entryCount = 2;
        group.entries = entries;
        (i == 0 ? common_repeat : common_clamp) = wgpuDeviceCreateBindGroup(device, &group);
    }
}

WGPUBindGroup ZrGpuStyled::texture_group(WGPUTextureView view) {
    auto it = group_of.find(view);
    if (it != group_of.end())
        return it->second;
    WGPUBindGroupEntry entry = WGPU_BIND_GROUP_ENTRY_INIT;
    entry.binding = 0;
    entry.textureView = view;
    WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    desc.layout = texture_layout;
    desc.entryCount = 1;
    desc.entries = &entry;
    WGPUBindGroup group = wgpuDeviceCreateBindGroup(device, &desc);
    group_of[view] = group;
    return group;
}

/* ------------------------------------------------------------------------------------------- */
/* Passes and draws */

void ZrGpuStyled::begin_pass(WGPUTextureView view, Kind kind, bool clear, int stencil_mode, WGPUTextureView resolve) {
    end_pass();
    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = view;
    color.resolveTarget = resolve;
    color.loadOp = clear ? WGPULoadOp_Clear : WGPULoadOp_Load;
    color.storeOp = WGPUStoreOp_Store;
    color.clearValue = {0, 0, 0, 0};
    /* stencil_mode: 0 no stencil, 1 the stencil kept, 2 cleared. */
    WGPURenderPassDepthStencilAttachment depth_stencil = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    depth_stencil.view = stencil.view;
    depth_stencil.depthLoadOp = WGPULoadOp_Undefined;
    depth_stencil.depthStoreOp = WGPUStoreOp_Undefined;
    depth_stencil.stencilLoadOp = stencil_mode == 2 ? WGPULoadOp_Clear : WGPULoadOp_Load;
    depth_stencil.stencilStoreOp = WGPUStoreOp_Store;
    depth_stencil.stencilClearValue = 0;
    WGPURenderPassDescriptor desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    desc.colorAttachmentCount = 1;
    desc.colorAttachments = &color;
    desc.depthStencilAttachment = stencil_mode ? &depth_stencil : nullptr;
    pass = wgpuCommandEncoderBeginRenderPass(encoder, &desc);
    pass_kind = kind;
    pass_layer = -1;
}

void ZrGpuStyled::end_pass() {
    if (!pass)
        return;
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    pass = nullptr;
    pass_layer = -1;
}

/* The draws go to the top layer: its pass is opened again after work on other targets. */
void ZrGpuStyled::layer_pass() {
    const int top = layer_count - 1;
    if (pass && pass_layer == top)
        return;
    begin_pass(layers[static_cast<size_t>(top)].view, Kind::Layer, false, stencil_cleared ? 1 : 2);
    stencil_cleared = true;
    pass_layer = top;
}

/* A multisampled layer cannot be sampled: a pass of its own resolves it into a plain texture. Drivers of Qualcomm's
 * chips leave the resolve out when nothing is drawn in the pass, and the menus stayed invisible. So the pass draws a
 * quad that is transparent and changes nothing. */
void ZrGpuStyled::resolve_layer(int layer, Target &into) {
    begin_pass(layers[static_cast<size_t>(layer)].view, Kind::Layer, false, stencil_cleared ? 1 : 2, into.view);
    stencil_cleared = true;
    Uniforms u = {};
    draw_quad(Prog::StencilQuad, Blend::Premultiplied, Stencil::Always, 0, nullptr, nullptr,
              Rect{0, 0, static_cast<float>(width), static_cast<float>(height)}, Rect{0, 0, 1, 1},
              IRect{0, 0, width, height}, u);
    end_pass();
}

uint32_t ZrGpuStyled::push(const Uniforms &u) {
    const size_t offset = uniform_data.size();
    if (offset / kUniformSlot >= uniform_capacity) {
        uniform_overflow = true;
        return 0;
    }
    uniform_data.resize(offset + kUniformSlot);
    std::memcpy(uniform_data.data() + offset, &u, sizeof(Uniforms));
    return static_cast<uint32_t>(offset);
}

void ZrGpuStyled::scissor(IRect r) {
    /* The device refuses a scissor rectangle outside the target. */
    const int x0 = std::clamp(r.x0, 0, width), y0 = std::clamp(r.y0, 0, height);
    const int x1 = std::clamp(r.x1, x0, width), y1 = std::clamp(r.y1, y0, height);
    wgpuRenderPassEncoderSetScissorRect(pass, static_cast<uint32_t>(x0), static_cast<uint32_t>(y0),
                                        static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0));
}

IRect op_scissor(const ZrGpuStyledOp &op, int width, int height) {
    IRect full = {0, 0, width, height};
    if (!op.scissor)
        return full;
    IRect r = {op.scissor_x, op.scissor_y, op.scissor_x + op.scissor_w, op.scissor_y + op.scissor_h};
    r.x0 = std::clamp(r.x0, 0, width);
    r.y0 = std::clamp(r.y0, 0, height);
    r.x1 = std::clamp(r.x1, r.x0, width);
    r.y1 = std::clamp(r.y1, r.y0, height);
    return r;
}

void ZrGpuStyled::draw_triangles(const ZrGpuStyledOp &op, const ZrGpuStyledList &list, Prog prog, WGPUBindGroup texture,
                                 Stencil stencil_mode, Blend blend, uint32_t ref, Uniforms &u) {
    layer_pass();
    if (op.transform > 0 && op.transform <= list.transform_count)
        multiply(projection, list.transforms + static_cast<size_t>(op.transform - 1) * 16, u.transform);
    else
        std::memcpy(u.transform, projection, sizeof(projection));
    set4(u.translate, op.translate[0], op.translate[1], 0, 0);
    const uint32_t offset = push(u);
    wgpuRenderPassEncoderSetPipeline(pass, pipeline(prog, stencil_mode, blend, Kind::Layer));
    wgpuRenderPassEncoderSetBindGroup(pass, 0, common_repeat, 1, &offset);
    wgpuRenderPassEncoderSetBindGroup(pass, 1, texture ? texture : white.group, 0, nullptr);
    wgpuRenderPassEncoderSetBindGroup(pass, 2, white.group, 0, nullptr);
    wgpuRenderPassEncoderSetStencilReference(pass, ref);
    scissor(op_scissor(op, width, height));
    wgpuRenderPassEncoderSetVertexBuffer(pass, 0, vertices, 0, WGPU_WHOLE_SIZE);
    wgpuRenderPassEncoderSetIndexBuffer(pass, indices, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
    wgpuRenderPassEncoderDrawIndexed(pass, op.index_count, 1, op.first_index, op.base_vertex, 0);
}

/* A rectangle (dst, in pixels of the target) that shows the part uv of a texture. */
void ZrGpuStyled::draw_quad(Prog prog, Blend blend, Stencil stencil_mode, uint32_t ref, WGPUBindGroup texture,
                            WGPUBindGroup mask, Rect dst, Rect uv, IRect clip, Uniforms &u) {
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    set4(u.dst, dst.x0 / w * 2.0f - 1.0f, 1.0f - dst.y0 / h * 2.0f, dst.x1 / w * 2.0f - 1.0f, 1.0f - dst.y1 / h * 2.0f);
    set4(u.uvr, uv.x0, uv.y0, uv.x1, uv.y1);
    const uint32_t offset = push(u);
    wgpuRenderPassEncoderSetPipeline(pass, pipeline(prog, stencil_mode, blend, pass_kind));
    wgpuRenderPassEncoderSetBindGroup(pass, 0, common_clamp, 1, &offset);
    wgpuRenderPassEncoderSetBindGroup(pass, 1, texture ? texture : white.group, 0, nullptr);
    wgpuRenderPassEncoderSetBindGroup(pass, 2, mask ? mask : white.group, 0, nullptr);
    if (pass_kind == Kind::Layer)
        wgpuRenderPassEncoderSetStencilReference(pass, ref);
    scissor(clip);
    wgpuRenderPassEncoderDraw(pass, 6, 1, 0, 0);
}

void ZrGpuStyled::blur(float sigma, Target &source_destination, Target &temp, IRect window) {
    int pass_level = 0;
    sigma_to_parameters(sigma, pass_level, sigma);
    const int w = width, h = height;
    const Rect full = {0, 0, static_cast<float>(w), static_cast<float>(h)};
    const Rect full_uv = {0, 0, 1, 1};
    Uniforms u = {};

    /* Halved again and again first, so that a large blur runs at a small size. */
    IRect region = window;
    const float scale_x = w % 2 == 1 ? 1.0f - 1.0f / static_cast<float>(w) : 1.0f;
    const float scale_y = h % 2 == 1 ? 1.0f - 1.0f / static_cast<float>(h) : 1.0f;
    for (int i = 0; i < pass_level; i++) {
        region.x0 = (region.x0 + 1) / 2;
        region.y0 = (region.y0 + 1) / 2;
        region.x1 = std::max(region.x1 / 2, region.x0);
        region.y1 = std::max(region.y1 / 2, region.y0);
        const bool from_source = i % 2 == 0;
        begin_pass((from_source ? temp : source_destination).view, Kind::Postprocess, false, 0);
        draw_quad(Prog::Blit, Blend::Replace, Stencil::None, 0, (from_source ? source_destination : temp).group,
                  nullptr, Rect{0, 0, static_cast<float>(w / 2), static_cast<float>(h / 2)},
                  Rect{0, 0, scale_x, scale_y}, region, u);
    }
    if (pass_level % 2 == 0) {
        begin_pass(temp.view, Kind::Postprocess, false, 0);
        draw_quad(Prog::Blit, Blend::Replace, Stencil::None, 0, source_destination.group, nullptr, full, full_uv,
                  region, u);
    }

    blur_weights(u.weights, sigma);
    tex_coord_limits(u.tc, region, w, h);
    begin_pass(source_destination.view, Kind::Postprocess, false, 0);
    set4(u.texel, 0.0f, 1.0f / static_cast<float>(h), 0, 0);
    draw_quad(Prog::Blur, Blend::Replace, Stencil::None, 0, temp.group, nullptr, full, full_uv, region, u);
    /* Cleared, so that the edges stay clear when the result is scaled up. */
    begin_pass(temp.view, Kind::Postprocess, true, 0);
    set4(u.texel, 1.0f / static_cast<float>(w), 0.0f, 0, 0);
    draw_quad(Prog::Blur, Blend::Replace, Stencil::None, 0, source_destination.group, nullptr, full, full_uv, region,
              u);

    /* Back up to the window's size, then once more by an exact power of two, which keeps the result
     * steady while things move (as RmlUi's GL3 renderer does). */
    begin_pass(source_destination.view, Kind::Postprocess, false, 0);
    const Rect source_uv = {
        static_cast<float>(region.x0) / static_cast<float>(w), static_cast<float>(region.y0) / static_cast<float>(h),
        static_cast<float>(region.x1) / static_cast<float>(w), static_cast<float>(region.y1) / static_cast<float>(h)};
    draw_quad(Prog::Blit, Blend::Replace, Stencil::None, 0, temp.group, nullptr,
              Rect{static_cast<float>(window.x0), static_cast<float>(window.y0), static_cast<float>(window.x1),
                   static_cast<float>(window.y1)},
              source_uv, window, u);
    const int factor = 1 << pass_level;
    const IRect exact = {region.x0 * factor, region.y0 * factor, region.x1 * factor, region.y1 * factor};
    if (exact.x0 != window.x0 || exact.y0 != window.y0 || exact.x1 != window.x1 || exact.y1 != window.y1)
        draw_quad(Prog::Blit, Blend::Replace, Stencil::None, 0, temp.group, nullptr,
                  Rect{static_cast<float>(exact.x0), static_cast<float>(exact.y0), static_cast<float>(exact.x1),
                       static_cast<float>(exact.y1)},
                  source_uv, window, u);
    end_pass();
}

void ZrGpuStyled::filters(const ZrGpuStyledList &list, const ZrGpuStyledOp &op, IRect window) {
    const Rect full = {0, 0, static_cast<float>(width), static_cast<float>(height)};
    const Rect full_uv = {0, 0, 1, 1};
    for (uint32_t i = 0; i < op.filter_count; i++) {
        if (op.first_filter + i >= list.filter_count)
            break;
        const ZrGpuStyledFilter &f = list.filters[op.first_filter + i];
        post_target(1);
        if (f.kind == ZR_STYLED_FILTER_DROP_SHADOW)
            post_target(2);
        if (f.kind == ZR_STYLED_FILTER_MASK)
            post_target(3);
        Uniforms u = {};
        switch (f.kind) {
        case ZR_STYLED_FILTER_OPACITY:
        case ZR_STYLED_FILTER_COLOR:
            if (f.kind == ZR_STYLED_FILTER_COLOR)
                std::memcpy(u.color_matrix, f.matrix, sizeof(u.color_matrix));
            else
                identity(u.color_matrix);
            u.gparams[2] = f.kind == ZR_STYLED_FILTER_OPACITY ? f.value : 1.0f;
            begin_pass(post[1].view, Kind::Postprocess, true, 0);
            draw_quad(Prog::Filter, Blend::Replace, Stencil::None, 0, post[0].group, nullptr, full, full_uv, window, u);
            end_pass();
            std::swap(post[0], post[1]);
            break;
        case ZR_STYLED_FILTER_BLUR: blur(f.sigma, post[0], post[1], window); break;
        case ZR_STYLED_FILTER_DROP_SHADOW: {
            set4(u.color, f.color[0], f.color[1], f.color[2], f.color[3]);
            tex_coord_limits(u.tc, window, width, height);
            const float ox = -f.offset[0] / static_cast<float>(width), oy = -f.offset[1] / static_cast<float>(height);
            begin_pass(post[1].view, Kind::Postprocess, true, 0);
            draw_quad(Prog::Shadow, Blend::Replace, Stencil::None, 0, post[0].group, nullptr, full,
                      Rect{ox, oy, ox + 1.0f, oy + 1.0f}, window, u);
            end_pass();
            if (f.sigma >= 0.5f)
                blur(f.sigma, post[1], post[2], window);
            begin_pass(post[1].view, Kind::Postprocess, false, 0);
            draw_quad(Prog::Blit, Blend::Premultiplied, Stencil::None, 0, post[0].group, nullptr, full, full_uv, window,
                      u);
            end_pass();
            std::swap(post[0], post[1]);
            break;
        }
        case ZR_STYLED_FILTER_MASK:
            begin_pass(post[1].view, Kind::Postprocess, true, 0);
            draw_quad(Prog::Mask, Blend::Replace, Stencil::None, 0, post[0].group, post[3].group, full, full_uv, window,
                      u);
            end_pass();
            std::swap(post[0], post[1]);
            break;
        default: break;
        }
    }
}

void ZrGpuStyled::set_projection() {
    /* Pixels to clip space, with depth in 0 to 1 (RmlUi's own projection gives -1 to 1). */
    std::memset(projection, 0, sizeof(projection));
    projection[0] = 2.0f / static_cast<float>(width);
    projection[5] = -2.0f / static_cast<float>(height);
    projection[10] = -0.5f / 10000.0f;
    projection[12] = -1.0f;
    projection[13] = 1.0f;
    projection[14] = 0.5f;
    projection[15] = 1.0f;
}

void ZrGpuStyled::push_layer() {
    const size_t top = static_cast<size_t>(layer_count++);
    if (top >= layers.size())
        layers.resize(top + 1);
    Target &layer = layers[top];
    if (!layer.texture)
        make_target(layer, width, height, kLayerSamples, false, kColorFormat);
    layer.used = list_number;
    begin_pass(layer.view, Kind::Layer, true, stencil_cleared ? 1 : 2);
    stencil_cleared = true;
    pass_layer = static_cast<int>(top);
}

/* Draws the operations from first up to end into the targets in use. */
void ZrGpuStyled::run(const ZrGpuStyledList &list, uint32_t first, uint32_t end) {
    const Rect full = {0, 0, static_cast<float>(width), static_cast<float>(height)};
    const Rect full_uv = {0, 0, 1, 1};
    for (uint32_t i = first; i < end; i++) {
        const ZrGpuStyledOp &op = list.ops[i];
        const IRect clip = op_scissor(op, width, height);
        Uniforms u = {};
        switch (op.kind) {
        case ZR_STYLED_DRAW: {
            const Stencil test = op.clip ? Stencil::Equal : Stencil::Always;
            if (op.gradient > 0 && op.gradient <= list.gradient_count) {
                const ZrGpuStyledGradient &g = list.gradients[op.gradient - 1];
                set4(u.grad, g.p[0], g.p[1], g.v[0], g.v[1]);
                const int stops = std::clamp(g.stop_count, 0, ZR_STYLED_GRADIENT_STOPS);
                u.gparams[0] = static_cast<float>(g.function);
                u.gparams[1] = static_cast<float>(stops);
                std::memcpy(u.stop_pos, g.stop_positions, sizeof(u.stop_pos));
                std::memcpy(u.stop_colors, g.stop_colors, sizeof(u.stop_colors));
                draw_triangles(op, list, Prog::Gradient, nullptr, test, Blend::Premultiplied, stencil_value, u);
            } else {
                WGPUBindGroup group = op.texture ? texture_group(zr_gpu_texture_view(op.texture)) : nullptr;
                u.gparams[3] = zr_gpu_texture_single(op.texture) ? 1.0f : 0.0f; /* letters: one channel */
                draw_triangles(op, list, op.texture ? Prog::Texture : Prog::Color, group, test,
                                  Blend::Premultiplied, stencil_value, u);
            }
            break;
        }
        /* The clip mask follows RmlUi's GL3 renderer. The device cannot clear a part of the stencil
         * buffer, so a quad over the scissor area writes the cleared value. */
        case ZR_STYLED_CLIP_SET:
        case ZR_STYLED_CLIP_SET_INVERSE: {
            const bool inverse = op.kind == ZR_STYLED_CLIP_SET_INVERSE;
            layer_pass();
            draw_quad(Prog::StencilQuad, Blend::NoColor, Stencil::ClipReplace, inverse ? 1 : 0, nullptr, nullptr,
                         full, full_uv, clip, u);
            draw_triangles(op, list, Prog::Color, nullptr, Stencil::ClipReplace, Blend::NoColor, inverse ? 0 : 1,
                              u);
            stencil_value = 1;
            break;
        }
        case ZR_STYLED_CLIP_INTERSECT:
            draw_triangles(op, list, Prog::Color, nullptr, Stencil::ClipIncrement, Blend::NoColor, 0, u);
            stencil_value++;
            break;
        case ZR_STYLED_PUSH_LAYER: push_layer(); break;
        case ZR_STYLED_COMPOSITE: {
            const int source = static_cast<int>(op.layer_source), dest = static_cast<int>(op.layer_dest);
            if (source >= layer_count || dest >= layer_count)
                break;
            end_pass();
            resolve_layer(source, post_target(0));
            filters(list, op, clip);
            begin_pass(layers[static_cast<size_t>(dest)].view, Kind::Layer, false, 1);
            pass_layer = dest;
            draw_quad(Prog::Blit, op.replace ? Blend::Replace : Blend::Premultiplied,
                         op.clip ? Stencil::Equal : Stencil::Always, stencil_value, post[0].group, nullptr, full,
                         full_uv, clip, u);
            if (dest != layer_count - 1)
                end_pass();
            break;
        }
        case ZR_STYLED_POP_LAYER:
            if (layer_count > 1) {
                end_pass();
                layer_count--;
            }
            break;
        case ZR_STYLED_SAVE_TEXTURE: {
            if (!op.texture || clip.width() <= 0 || clip.height() <= 0)
                break;
            end_pass();
            resolve_layer(layer_count - 1, post_target(0));
            WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            from.texture = post[0].texture;
            from.origin = {static_cast<uint32_t>(clip.x0), static_cast<uint32_t>(clip.y0), 0};
            WGPUTexelCopyTextureInfo to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            to.texture = zr_gpu_texture_object(op.texture);
            int tw = 0, th = 0;
            zr_gpu_texture_size(op.texture, &tw, &th);
            WGPUExtent3D size = {static_cast<uint32_t>(std::min(clip.width(), tw)),
                                 static_cast<uint32_t>(std::min(clip.height(), th)), 1};
            wgpuCommandEncoderCopyTextureToTexture(encoder, &from, &to, &size);
            break;
        }
        case ZR_STYLED_SAVE_MASK: {
            end_pass();
            resolve_layer(layer_count - 1, post_target(0));
            WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            from.texture = post[0].texture;
            WGPUTexelCopyTextureInfo to = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            to.texture = post_target(3).texture;
            WGPUExtent3D size = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
            wgpuCommandEncoderCopyTextureToTexture(encoder, &from, &to, &size);
            break;
        }
        default: break;
        }
    }
}

/* Draws the pictures that RmlUi keeps as textures, and gives the parts of the list that drew them, which
 * the window's layers then leave out. Such a part starts with a layer over the base layer, ends when that
 * layer goes, saves a texture and draws nothing into the base layer. It lies in the top left corner, so
 * small targets hold it: three layers of a large window's size would take more memory than all the rest. */
void ZrGpuStyled::make_textures(const ZrGpuStyledList &list, std::vector<std::pair<uint32_t, uint32_t>> &parts) {
    int depth = 1, w = 0, h = 0;
    uint32_t first = 0;
    bool saves = false, inside = false;
    int part_w = 0, part_h = 0;
    for (uint32_t i = 0; i < list.op_count; i++) {
        const ZrGpuStyledOp &op = list.ops[i];
        if (op.kind == ZR_STYLED_PUSH_LAYER && ++depth == 2) {
            first = i;
            saves = false;
            inside = true;
            part_w = part_h = 0;
        }
        if (depth < 2)
            continue;
        if (op.kind == ZR_STYLED_POP_LAYER) {
            if (--depth == 1 && saves && inside) {
                parts.push_back({first, i + 1});
                w = std::max(w, part_w);
                h = std::max(h, part_h);
            }
            continue;
        }
        saves = saves || op.kind == ZR_STYLED_SAVE_TEXTURE;
        if (!op.scissor || op.kind == ZR_STYLED_SAVE_MASK ||
            (op.kind == ZR_STYLED_COMPOSITE && (op.layer_source == 0 || op.layer_dest == 0)))
            inside = false;
        part_w = std::max(part_w, op.scissor_x + op.scissor_w);
        part_h = std::max(part_h, op.scissor_y + op.scissor_h);
    }
    exchange_targets();
    if (!parts.empty()) {
        /* A clear edge around the picture, as in a layer of the window's size, and an even size. */
        w = (w + 16 + 63) & ~63;
        h = (h + 16 + 63) & ~63;
        if (w > width || h > height)
            ensure_targets(std::max(w, width), std::max(h, height));
        set_projection();
        small_used = list_number;
        for (const auto &[part, end] : parts) {
            layer_count = 1;
            stencil_cleared = false;
            stencil_value = 0;
            run(list, part, end);
            end_pass();
        }
    } else if (width && small_used + kTargetKept < list_number) {
        free_targets();
    }
    exchange_targets();
}

/* ------------------------------------------------------------------------------------------- */
/* The public calls */

ZrGpuStyled *zr_gpu_styled_create(WGPUDevice device, WGPUQueue queue) {
    ZrGpuStyled *s = new ZrGpuStyled;
    s->device = device;
    s->queue = queue;

    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = str(kShader);
    WGPUShaderModuleDescriptor module = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    module.nextInChain = &wgsl.chain;
    module.label = str("player menus");
    s->shader = wgpuDeviceCreateShaderModule(device, &module);

    WGPUBindGroupLayoutEntry common[2] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    common[0].binding = 0;
    common[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    common[0].buffer.type = WGPUBufferBindingType_Uniform;
    common[0].buffer.hasDynamicOffset = true;
    common[0].buffer.minBindingSize = sizeof(Uniforms);
    common[1].binding = 1;
    common[1].visibility = WGPUShaderStage_Fragment;
    common[1].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor common_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    common_desc.entryCount = 2;
    common_desc.entries = common;
    s->common_layout = wgpuDeviceCreateBindGroupLayout(device, &common_desc);

    WGPUBindGroupLayoutEntry texture = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    texture.binding = 0;
    texture.visibility = WGPUShaderStage_Fragment;
    texture.texture.sampleType = WGPUTextureSampleType_Float;
    texture.texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor texture_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    texture_desc.entryCount = 1;
    texture_desc.entries = &texture;
    s->texture_layout = wgpuDeviceCreateBindGroupLayout(device, &texture_desc);

    WGPUBindGroupLayout groups[3] = {s->common_layout, s->texture_layout, s->texture_layout};
    WGPUPipelineLayoutDescriptor layout = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    layout.bindGroupLayoutCount = 3;
    layout.bindGroupLayouts = groups;
    s->pipeline_layout = wgpuDeviceCreatePipelineLayout(device, &layout);

    WGPUSamplerDescriptor sampler = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sampler.magFilter = WGPUFilterMode_Linear;
    sampler.minFilter = WGPUFilterMode_Linear;
    sampler.addressModeU = sampler.addressModeV = WGPUAddressMode_Repeat;
    s->sampler_repeat = wgpuDeviceCreateSampler(device, &sampler);
    sampler.addressModeU = sampler.addressModeV = WGPUAddressMode_ClampToEdge;
    s->sampler_clamp = wgpuDeviceCreateSampler(device, &sampler);

    s->make_target(s->white, 1, 1, 1, true, kColorFormat);
    const uint8_t white[4] = {255, 255, 255, 255};
    WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    destination.texture = s->white.texture;
    WGPUTexelCopyBufferLayout pixels = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    pixels.bytesPerRow = 4;
    pixels.rowsPerImage = 1;
    WGPUExtent3D one = {1, 1, 1};
    wgpuQueueWriteTexture(queue, &destination, white, sizeof(white), &pixels, &one);
    return s;
}

void zr_gpu_styled_destroy(ZrGpuStyled *s) {
    if (!s)
        return;
    zr_gpu_styled_rest(s);
    for (auto &entry : s->group_of)
        wgpuBindGroupRelease(entry.second);
    s->group_of.clear();
    s->free_target(s->white);
    for (auto &entry : s->pipelines)
        wgpuRenderPipelineRelease(entry.second);
    if (s->uniforms) {
        wgpuBindGroupRelease(s->common_repeat);
        wgpuBindGroupRelease(s->common_clamp);
        wgpuBufferRelease(s->uniforms);
    }
    if (s->vertices)
        wgpuBufferRelease(s->vertices);
    if (s->indices)
        wgpuBufferRelease(s->indices);
    wgpuSamplerRelease(s->sampler_repeat);
    wgpuSamplerRelease(s->sampler_clamp);
    wgpuPipelineLayoutRelease(s->pipeline_layout);
    wgpuBindGroupLayoutRelease(s->texture_layout);
    wgpuBindGroupLayoutRelease(s->common_layout);
    wgpuShaderModuleRelease(s->shader);
    delete s;
}

namespace {

void grow(WGPUDevice device, WGPUBuffer *buffer, uint64_t *capacity, uint64_t size, WGPUBufferUsage usage) {
    if (*buffer && *capacity >= size)
        return;
    if (*buffer)
        wgpuBufferRelease(*buffer);
    *capacity = std::max<uint64_t>(size * 2, 4096);
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.usage = usage | WGPUBufferUsage_CopyDst;
    desc.size = *capacity;
    *buffer = wgpuDeviceCreateBuffer(device, &desc);
}

} // namespace

void zr_gpu_styled_rest(ZrGpuStyled *s) {
    if (!s)
        return;
    for (int i = 0; i < 2; i++) {
        if (s->width)
            s->free_targets();
        s->exchange_targets();
    }
}

void zr_gpu_styled_trim(ZrGpuStyled *s) {
    if (!s)
        return;
    zr_gpu_styled_rest(s);
    for (auto &entry : s->group_of)
        wgpuBindGroupRelease(entry.second);
    s->group_of.clear();
    if (s->vertices)
        wgpuBufferRelease(s->vertices);
    if (s->indices)
        wgpuBufferRelease(s->indices);
    s->vertices = s->indices = nullptr;
    s->vertex_capacity = s->index_capacity = 0;
}

void zr_gpu_styled_forget_texture(ZrGpuStyled *s, WGPUTextureView view) {
    if (!s || !view)
        return;
    auto it = s->group_of.find(view);
    if (it != s->group_of.end()) {
        wgpuBindGroupRelease(it->second);
        s->group_of.erase(it);
    }
}

/* The list's triangles for the commands that follow. */
static void begin_list(ZrGpuStyled *s, WGPUCommandEncoder encoder, const ZrGpuStyledList *list) {
    /* The base layer, resolved and drawn, and more than the largest blur takes. */
    uint32_t draws = 2 + list->filter_count * 20;
    for (uint32_t i = 0; i < list->op_count; i++) {
        const int kind = list->ops[i].kind;
        const bool two = kind == ZR_STYLED_CLIP_SET || kind == ZR_STYLED_CLIP_SET_INVERSE || kind == ZR_STYLED_COMPOSITE;
        draws += two ? 2 : 1;
    }
    s->ensure_uniforms(draws);
    s->uniform_data.clear();
    s->encoder = encoder;

    const uint64_t vertex_bytes = (static_cast<uint64_t>(list->vertex_count) * sizeof(ZrGpuStyledVertex) + 3) & ~3ull;
    const uint64_t index_bytes = static_cast<uint64_t>(list->index_count) * sizeof(uint32_t);
    grow(s->device, &s->vertices, &s->vertex_capacity, std::max<uint64_t>(vertex_bytes, 4), WGPUBufferUsage_Vertex);
    grow(s->device, &s->indices, &s->index_capacity, std::max<uint64_t>(index_bytes, 4), WGPUBufferUsage_Index);
    if (list->vertex_count)
        wgpuQueueWriteBuffer(s->queue, s->vertices, 0, list->vertices,
                             static_cast<size_t>(list->vertex_count) * sizeof(ZrGpuStyledVertex));
    if (list->index_count)
        wgpuQueueWriteBuffer(s->queue, s->indices, 0, list->indices, static_cast<size_t>(index_bytes));

    s->list_number++;
}

static void end_list(ZrGpuStyled *s) {
    if (!s->uniform_data.empty())
        wgpuQueueWriteBuffer(s->queue, s->uniforms, 0, s->uniform_data.data(), s->uniform_data.size());
    s->encoder = nullptr;
}

void zr_gpu_styled_textures(ZrGpuStyled *s, WGPUCommandEncoder encoder, const ZrGpuStyledList *list,
                            std::vector<std::pair<uint32_t, uint32_t>> &parts) {
    if (!s || !list || list->op_count == 0)
        return;
    begin_list(s, encoder, list);
    s->make_textures(*list, parts);
    end_list(s);
}

void zr_gpu_styled_record(ZrGpuStyled *s, WGPUCommandEncoder encoder, WGPUTextureView target, WGPUTextureFormat format,
                          int width, int height, const ZrGpuStyledList *list) {
    if (!s || !list || list->op_count == 0 || width <= 0 || height <= 0)
        return;
    s->target_format = format;
    begin_list(s, encoder, list);
    std::vector<std::pair<uint32_t, uint32_t>> parts;
    s->make_textures(*list, parts);

    s->ensure_targets(width, height);
    s->set_projection();
    s->layer_count = 0;
    s->stencil_cleared = false;
    s->stencil_value = 0;
    s->push_layer();
    uint32_t first = 0;
    for (const auto &[part, end] : parts) {
        s->run(*list, first, part);
        first = end;
    }
    s->run(*list, first, list->op_count);

    const Rect full = {0, 0, static_cast<float>(width), static_cast<float>(height)};
    const Rect full_uv = {0, 0, 1, 1};
    /* The base layer over the picture. */
    s->end_pass();
    s->resolve_layer(0, s->post_target(0));
    s->begin_pass(target, Kind::Target, false, 0);
    Uniforms u = {};
    s->draw_quad(Prog::Blit, Blend::Premultiplied, Stencil::None, 0, s->post[0].group, nullptr, full, full_uv,
                 IRect{0, 0, width, height}, u);
    s->end_pass();
    end_list(s);
}
