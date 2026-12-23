/* The player's menus (zui.h): RmlUi with a render interface that records its drawing into a
 * ZrGpuStyledList, which base/render/gpu draws (zr_gpu_styled.cpp). */
#include "zohar/zui.h"

#include "zohar/zlog.h"

#include <RmlUi/Core.h>
#include <SDL3/SDL.h>
#include <RmlUi/Core/DecorationTypes.h>

#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STB_IMAGE_IMPLEMENTATION
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include <stb_image.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace {

int log_channel() {
    static int channel = zlog_channel("ui");
    return channel;
}

/* Time and messages for RmlUi. */
class SystemInterface : public Rml::SystemInterface {
  public:
    double GetElapsedTime() override { return static_cast<double>(zp_time_ns() - start_) / 1e9; }
    bool LogMessage(Rml::Log::Type type, const Rml::String &message) override {
        int level = ZLOG_DEBUG;
        if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT)
            level = ZLOG_ERROR;
        else if (type == Rml::Log::LT_WARNING)
            level = ZLOG_WARN;
        else if (type == Rml::Log::LT_INFO)
            level = ZLOG_INFO;
        zlog_write(log_channel(), level, "%s", message.c_str());
        return true;
    }
    void SetMouseCursor(const Rml::String &cursor_name) override {
        if (cursor_name == "pointer")
            zp_set_cursor(ZP_CURSOR_POINTER);
        else if (cursor_name == "text")
            zp_set_cursor(ZP_CURSOR_TEXT);
        else
            zp_set_cursor(ZP_CURSOR_DEFAULT);
    }
    /* Pasting into a line to type in (Control+V, Command+V on macOS). */
    void GetClipboardText(Rml::String &text) override {
        char *clipboard = SDL_GetClipboardText();
        text = clipboard ? clipboard : "";
        SDL_free(clipboard);
    }
    void SetClipboardText(const Rml::String &text) override { SDL_SetClipboardText(text.c_str()); }

  private:
    uint64_t start_ = zp_time_ns();
};

/* RmlUi's drawing, recorded. A geometry's triangles are copied into the list the first time a
 * build draws them. */
struct Geometry {
    std::vector<ZrGpuStyledVertex> vertices;
    std::vector<uint32_t> indices;
    uint64_t build = 0; /* the build that copied them last */
    uint32_t first_index = 0;
    int32_t base_vertex = 0;
};

/* zui_next_texture_bc7. */
const void *g_next_blocks = nullptr;
int g_next_width = 0, g_next_height = 0;
ZrGpuDevice *g_gpu = nullptr;

class Recorder : public Rml::RenderInterface {
  public:
    explicit Recorder(ZrGpuDevice *gpu) : gpu_(gpu) { g_gpu = gpu; }
    ~Recorder() override {
        for (const Dead &dead : dead_)
            zr_gpu_texture_destroy(gpu_, dead.texture);
    }

    void begin_build() {
        build_++;
        /* A texture freed two builds ago is in no list that the render services still hold. */
        auto keep = std::remove_if(dead_.begin(), dead_.end(), [this](const Dead &dead) {
            if (dead.build + 2 > build_)
                return false;
            zr_gpu_texture_destroy(gpu_, dead.texture);
            return true;
        });
        dead_.erase(keep, dead_.end());
        vertices_.clear();
        indices_.clear();
        ops_.clear();
        transforms_.clear();
        filters_.clear();
        gradients_.clear();
        scissor_ = false;
        clip_ = false;
        transform_ = 0;
        layers_ = 1;
    }

    void trim() {
        for (const Dead &dead : dead_)
            zr_gpu_texture_destroy(gpu_, dead.texture);
        dead_.clear();
        if (gpu_)
            zr_gpu_trim(gpu_);
    }

    void set_gpu(ZrGpuDevice *gpu) {
        gpu_ = gpu;
        g_gpu = gpu;
    }

    const ZrGpuStyledList *list() {
        list_ = {};
        list_.vertices = vertices_.data();
        list_.vertex_count = static_cast<uint32_t>(vertices_.size());
        list_.indices = indices_.data();
        list_.index_count = static_cast<uint32_t>(indices_.size());
        list_.ops = ops_.data();
        list_.op_count = static_cast<uint32_t>(ops_.size());
        list_.transforms = transforms_.data();
        list_.transform_count = static_cast<uint32_t>(transforms_.size() / 16);
        list_.filters = filters_.data();
        list_.filter_count = static_cast<uint32_t>(filters_.size());
        list_.gradients = gradients_.data();
        list_.gradient_count = static_cast<uint32_t>(gradients_.size());
        return &list_;
    }

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                Rml::Span<const int> indices) override {
        Geometry *g = new Geometry;
        g->vertices.reserve(vertices.size());
        for (const Rml::Vertex &v : vertices) {
            ZrGpuStyledVertex out;
            out.x = v.position.x;
            out.y = v.position.y;
            std::memcpy(&out.color, &v.colour, 4);
            out.u = v.tex_coord.x;
            out.v = v.tex_coord.y;
            g->vertices.push_back(out);
        }
        g->indices.assign(indices.begin(), indices.end());
        return reinterpret_cast<Rml::CompiledGeometryHandle>(g);
    }

    void RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                        Rml::TextureHandle texture) override {
        ZrGpuStyledOp op = triangles(ZR_STYLED_DRAW, geometry, translation);
        op.clip = clip_;
        op.texture = reinterpret_cast<ZrGpuTexture *>(texture);
        ops_.push_back(op);
    }

    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override {
        delete reinterpret_cast<Geometry *>(geometry);
    }

    Rml::TextureHandle LoadTexture(Rml::Vector2i &dimensions, const Rml::String &source) override {
        int w = 0, h = 0, channels = 0;
        /* Read through SDL, which takes UTF-8 paths on every system. RmlUi drops the leading slash of an
         * absolute path when it resolves a picture against the document, so it is put back here. */
        std::string path = source;
#ifndef _WIN32
        if (!path.empty() && path[0] != '/' && !SDL_GetPathInfo(path.c_str(), nullptr))
            path.insert(path.begin(), '/');
#endif
        size_t file_size = 0;
        void *file = SDL_LoadFile(path.c_str(), &file_size);
        unsigned char *pixels = file ? stbi_load_from_memory(static_cast<const stbi_uc *>(file), static_cast<int>(file_size),
                                                             &w, &h, &channels, 4)
                                     : nullptr;
        SDL_free(file);
        if (!pixels) {
            zlog_write(log_channel(), ZLOG_WARN, "the picture %s cannot be read", source.c_str());
            return {};
        }
        /* RmlUi's colors are premultiplied. */
        const size_t size = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
        for (size_t i = 0; i < size; i += 4)
            for (size_t c = 0; c < 3; c++)
                pixels[i + c] = static_cast<unsigned char>(pixels[i + c] * pixels[i + 3] / 255);
        dimensions = {w, h};
        Rml::TextureHandle handle = GenerateTexture({reinterpret_cast<const Rml::byte *>(pixels), size}, dimensions);
        stbi_image_free(pixels);
        return handle;
    }

    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i size) override {
        if (g_next_blocks && g_next_width == size.x && g_next_height == size.y && zr_gpu_has_bc7(gpu_)) {
            const void *blocks = g_next_blocks;
            g_next_blocks = nullptr;
            ZrGpuTexture *t = zr_gpu_texture_create(gpu_, size.x, size.y, ZR_GPU_FORMAT_BC7,
                                                    ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
            if (t)
                zr_gpu_texture_write_blocks(gpu_, t, blocks);
            return reinterpret_cast<Rml::TextureHandle>(t);
        }
        g_next_blocks = nullptr;
        /* White with coverage, as RmlUi draws letters: one channel, a quarter of the memory. */
        const size_t texels = static_cast<size_t>(std::max(size.x, 0)) * static_cast<size_t>(std::max(size.y, 0));
        bool single = source.data() && source.size() >= texels * 4 && texels > 0;
        for (size_t i = 0; single && i < texels; i++) {
            const Rml::byte *p = source.data() + i * 4;
            single = p[0] == p[3] && p[1] == p[3] && p[2] == p[3];
        }
        if (single) {
            std::vector<Rml::byte> coverage(texels);
            for (size_t i = 0; i < texels; i++)
                coverage[i] = source[i * 4 + 3];
            ZrGpuTexture *t = zr_gpu_texture_create(gpu_, size.x, size.y, ZR_GPU_FORMAT_R8,
                                                    ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
            if (t)
                zr_gpu_texture_write_packed(gpu_, t, 0, 0, size.x, size.y, coverage.data());
            return reinterpret_cast<Rml::TextureHandle>(t);
        }
        ZrGpuTexture *t = zr_gpu_texture_create(gpu_, std::max(size.x, 1), std::max(size.y, 1), ZR_GPU_FORMAT_RGBA8,
                                                ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        if (t && source.data())
            zr_gpu_texture_write(gpu_, t, 0, 0, size.x, size.y, source.data());
        return reinterpret_cast<Rml::TextureHandle>(t);
    }

    void ReleaseTexture(Rml::TextureHandle texture) override {
        if (texture)
            dead_.push_back({reinterpret_cast<ZrGpuTexture *>(texture), build_});
    }

    void EnableScissorRegion(bool enable) override { scissor_ = enable; }
    void SetScissorRegion(Rml::Rectanglei region) override {
        scissor_ = true;
        scissor_rect_ = region;
    }

    void EnableClipMask(bool enable) override { clip_ = enable; }
    void RenderToClipMask(Rml::ClipMaskOperation operation, Rml::CompiledGeometryHandle geometry,
                          Rml::Vector2f translation) override {
        int kind = ZR_STYLED_CLIP_SET;
        if (operation == Rml::ClipMaskOperation::SetInverse)
            kind = ZR_STYLED_CLIP_SET_INVERSE;
        else if (operation == Rml::ClipMaskOperation::Intersect)
            kind = ZR_STYLED_CLIP_INTERSECT;
        ops_.push_back(triangles(kind, geometry, translation));
    }

    void SetTransform(const Rml::Matrix4f *transform) override {
        if (!transform) {
            transform_ = 0;
            return;
        }
        const Rml::ColumnMajorMatrix4f m = *transform;
        transforms_.insert(transforms_.end(), m.data(), m.data() + 16);
        transform_ = static_cast<uint32_t>(transforms_.size() / 16);
    }

    Rml::LayerHandle PushLayer() override {
        ops_.push_back(state(ZR_STYLED_PUSH_LAYER));
        return static_cast<Rml::LayerHandle>(layers_++);
    }

    void CompositeLayers(Rml::LayerHandle source, Rml::LayerHandle destination, Rml::BlendMode blend_mode,
                         Rml::Span<const Rml::CompiledFilterHandle> filters) override {
        ZrGpuStyledOp op = state(ZR_STYLED_COMPOSITE);
        op.clip = clip_;
        op.replace = blend_mode == Rml::BlendMode::Replace;
        op.layer_source = static_cast<uint32_t>(source);
        op.layer_dest = static_cast<uint32_t>(destination);
        op.first_filter = static_cast<uint32_t>(filters_.size());
        for (Rml::CompiledFilterHandle f : filters) {
            if (f)
                filters_.push_back(*reinterpret_cast<const ZrGpuStyledFilter *>(f));
        }
        op.filter_count = static_cast<uint32_t>(filters_.size()) - op.first_filter;
        ops_.push_back(op);
    }

    void PopLayer() override {
        ops_.push_back(state(ZR_STYLED_POP_LAYER));
        layers_--;
    }

    Rml::TextureHandle SaveLayerAsTexture() override {
        if (!scissor_ || scissor_rect_.Width() <= 0 || scissor_rect_.Height() <= 0)
            return {};
        ZrGpuTexture *t = zr_gpu_texture_create(gpu_, scissor_rect_.Width(), scissor_rect_.Height(),
                                                ZR_GPU_FORMAT_RGBA8, ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        if (!t)
            return {};
        ZrGpuStyledOp op = state(ZR_STYLED_SAVE_TEXTURE);
        op.texture = t;
        ops_.push_back(op);
        return reinterpret_cast<Rml::TextureHandle>(t);
    }

    Rml::CompiledFilterHandle SaveLayerAsMaskImage() override {
        ops_.push_back(state(ZR_STYLED_SAVE_MASK));
        ZrGpuStyledFilter *f = new ZrGpuStyledFilter{};
        f->kind = ZR_STYLED_FILTER_MASK;
        return reinterpret_cast<Rml::CompiledFilterHandle>(f);
    }

    /* The filters and their color matrices of RmlUi's GL3 renderer. */
    Rml::CompiledFilterHandle CompileFilter(const Rml::String &name, const Rml::Dictionary &parameters) override {
        ZrGpuStyledFilter f = {};
        Rml::Matrix4f matrix = Rml::Matrix4f::Identity();
        bool color = false;
        if (name == "opacity") {
            f.kind = ZR_STYLED_FILTER_OPACITY;
            f.value = Rml::Get(parameters, "value", 1.0f);
        } else if (name == "blur") {
            f.kind = ZR_STYLED_FILTER_BLUR;
            f.sigma = Rml::Get(parameters, "sigma", 1.0f);
        } else if (name == "drop-shadow") {
            f.kind = ZR_STYLED_FILTER_DROP_SHADOW;
            f.sigma = Rml::Get(parameters, "sigma", 0.0f);
            const Rml::ColourbPremultiplied c = Rml::Get(parameters, "color", Rml::Colourb()).ToPremultiplied();
            f.color[0] = c.red / 255.0f;
            f.color[1] = c.green / 255.0f;
            f.color[2] = c.blue / 255.0f;
            f.color[3] = c.alpha / 255.0f;
            const Rml::Vector2f offset = Rml::Get(parameters, "offset", Rml::Vector2f(0.0f));
            f.offset[0] = offset.x;
            f.offset[1] = offset.y;
        } else if (name == "brightness") {
            const float v = Rml::Get(parameters, "value", 1.0f);
            matrix = Rml::Matrix4f::Diag(v, v, v, 1.0f);
            color = true;
        } else if (name == "contrast") {
            const float v = Rml::Get(parameters, "value", 1.0f);
            const float gray = 0.5f - 0.5f * v;
            matrix = Rml::Matrix4f::Diag(v, v, v, 1.0f);
            matrix.SetColumn(3, Rml::Vector4f(gray, gray, gray, 1.0f));
            color = true;
        } else if (name == "invert") {
            const float v = Rml::Math::Clamp(Rml::Get(parameters, "value", 1.0f), 0.0f, 1.0f);
            const float inverted = 1.0f - 2.0f * v;
            matrix = Rml::Matrix4f::Diag(inverted, inverted, inverted, 1.0f);
            matrix.SetColumn(3, Rml::Vector4f(v, v, v, 1.0f));
            color = true;
        } else if (name == "grayscale") {
            const float v = Rml::Get(parameters, "value", 1.0f);
            const float r = 1.0f - v;
            const Rml::Vector3f g = v * Rml::Vector3f(0.2126f, 0.7152f, 0.0722f);
            matrix = Rml::Matrix4f::FromRows({g.x + r, g.y, g.z, 0.0f}, {g.x, g.y + r, g.z, 0.0f},
                                             {g.x, g.y, g.z + r, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f});
            color = true;
        } else if (name == "sepia") {
            const float v = Rml::Get(parameters, "value", 1.0f);
            const float r = 1.0f - v;
            const Rml::Vector3f rm = v * Rml::Vector3f(0.393f, 0.769f, 0.189f);
            const Rml::Vector3f gm = v * Rml::Vector3f(0.349f, 0.686f, 0.168f);
            const Rml::Vector3f bm = v * Rml::Vector3f(0.272f, 0.534f, 0.131f);
            matrix = Rml::Matrix4f::FromRows({rm.x + r, rm.y, rm.z, 0.0f}, {gm.x, gm.y + r, gm.z, 0.0f},
                                             {bm.x, bm.y, bm.z + r, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f});
            color = true;
        } else if (name == "hue-rotate") {
            const float v = Rml::Get(parameters, "value", 1.0f);
            const float s = Rml::Math::Sin(v), c = Rml::Math::Cos(v);
            matrix = Rml::Matrix4f::FromRows({0.213f + 0.787f * c - 0.213f * s, 0.715f - 0.715f * c - 0.715f * s,
                                              0.072f - 0.072f * c + 0.928f * s, 0.0f},
                                             {0.213f - 0.213f * c + 0.143f * s, 0.715f + 0.285f * c + 0.140f * s,
                                              0.072f - 0.072f * c - 0.283f * s, 0.0f},
                                             {0.213f - 0.213f * c - 0.787f * s, 0.715f - 0.715f * c + 0.715f * s,
                                              0.072f + 0.928f * c + 0.072f * s, 0.0f},
                                             {0.0f, 0.0f, 0.0f, 1.0f});
            color = true;
        } else if (name == "saturate") {
            const float v = Rml::Get(parameters, "value", 1.0f);
            matrix = Rml::Matrix4f::FromRows({0.213f + 0.787f * v, 0.715f - 0.715f * v, 0.072f - 0.072f * v, 0.0f},
                                             {0.213f - 0.213f * v, 0.715f + 0.285f * v, 0.072f - 0.072f * v, 0.0f},
                                             {0.213f - 0.213f * v, 0.715f - 0.715f * v, 0.072f + 0.928f * v, 0.0f},
                                             {0.0f, 0.0f, 0.0f, 1.0f});
            color = true;
        } else {
            zlog_write(log_channel(), ZLOG_WARN, "the filter '%s' is not supported", name.c_str());
            return {};
        }
        if (color) {
            f.kind = ZR_STYLED_FILTER_COLOR;
            const Rml::ColumnMajorMatrix4f m = matrix;
            std::memcpy(f.matrix, m.data(), sizeof(f.matrix));
        }
        return reinterpret_cast<Rml::CompiledFilterHandle>(new ZrGpuStyledFilter(f));
    }

    void ReleaseFilter(Rml::CompiledFilterHandle filter) override {
        delete reinterpret_cast<ZrGpuStyledFilter *>(filter);
    }

    Rml::CompiledShaderHandle CompileShader(const Rml::String &name, const Rml::Dictionary &parameters) override {
        ZrGpuStyledGradient g = {};
        const bool repeating = Rml::Get(parameters, "repeating", false);
        Rml::Vector2f p, v;
        if (name == "linear-gradient") {
            g.function = repeating ? ZR_STYLED_GRADIENT_REPEATING_LINEAR : ZR_STYLED_GRADIENT_LINEAR;
            p = Rml::Get(parameters, "p0", Rml::Vector2f(0.0f));
            v = Rml::Get(parameters, "p1", Rml::Vector2f(0.0f)) - p;
        } else if (name == "radial-gradient") {
            g.function = repeating ? ZR_STYLED_GRADIENT_REPEATING_RADIAL : ZR_STYLED_GRADIENT_RADIAL;
            p = Rml::Get(parameters, "center", Rml::Vector2f(0.0f));
            v = Rml::Vector2f(1.0f) / Rml::Get(parameters, "radius", Rml::Vector2f(1.0f));
        } else if (name == "conic-gradient") {
            g.function = repeating ? ZR_STYLED_GRADIENT_REPEATING_CONIC : ZR_STYLED_GRADIENT_CONIC;
            p = Rml::Get(parameters, "center", Rml::Vector2f(0.0f));
            const float angle = Rml::Get(parameters, "angle", 0.0f);
            v = {Rml::Math::Cos(angle), Rml::Math::Sin(angle)};
        } else {
            zlog_write(log_channel(), ZLOG_WARN, "the shader '%s' is not supported", name.c_str());
            return {};
        }
        g.p[0] = p.x;
        g.p[1] = p.y;
        g.v[0] = v.x;
        g.v[1] = v.y;
        auto it = parameters.find("color_stop_list");
        if (it == parameters.end() || it->second.GetType() != Rml::Variant::COLORSTOPLIST)
            return {};
        const Rml::ColorStopList &stops = it->second.GetReference<Rml::ColorStopList>();
        g.stop_count = std::min(static_cast<int>(stops.size()), ZR_STYLED_GRADIENT_STOPS);
        for (int i = 0; i < g.stop_count; i++) {
            const Rml::ColorStop &stop = stops[static_cast<size_t>(i)];
            g.stop_positions[i] = stop.position.number;
            g.stop_colors[i][0] = stop.color.red / 255.0f;
            g.stop_colors[i][1] = stop.color.green / 255.0f;
            g.stop_colors[i][2] = stop.color.blue / 255.0f;
            g.stop_colors[i][3] = stop.color.alpha / 255.0f;
        }
        return reinterpret_cast<Rml::CompiledShaderHandle>(new ZrGpuStyledGradient(g));
    }

    void RenderShader(Rml::CompiledShaderHandle shader, Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                      Rml::TextureHandle) override {
        gradients_.push_back(*reinterpret_cast<const ZrGpuStyledGradient *>(shader));
        ZrGpuStyledOp op = triangles(ZR_STYLED_DRAW, geometry, translation);
        op.clip = clip_;
        op.gradient = static_cast<uint32_t>(gradients_.size());
        ops_.push_back(op);
    }

    void ReleaseShader(Rml::CompiledShaderHandle shader) override {
        delete reinterpret_cast<ZrGpuStyledGradient *>(shader);
    }

  private:
    struct Dead {
        ZrGpuTexture *texture;
        uint64_t build;
    };

    /* An op with the current scissor area. */
    ZrGpuStyledOp state(int kind) const {
        ZrGpuStyledOp op = {};
        op.kind = static_cast<uint8_t>(kind);
        op.scissor = scissor_ ? 1 : 0;
        op.scissor_x = scissor_rect_.Left();
        op.scissor_y = scissor_rect_.Top();
        op.scissor_w = scissor_rect_.Width();
        op.scissor_h = scissor_rect_.Height();
        return op;
    }

    /* An op that draws a geometry, whose triangles join the list once per build. */
    ZrGpuStyledOp triangles(int kind, Rml::CompiledGeometryHandle handle, Rml::Vector2f translation) {
        Geometry &g = *reinterpret_cast<Geometry *>(handle);
        if (g.build != build_) {
            g.build = build_;
            g.base_vertex = static_cast<int32_t>(vertices_.size());
            g.first_index = static_cast<uint32_t>(indices_.size());
            vertices_.insert(vertices_.end(), g.vertices.begin(), g.vertices.end());
            indices_.insert(indices_.end(), g.indices.begin(), g.indices.end());
        }
        ZrGpuStyledOp op = state(kind);
        op.first_index = g.first_index;
        op.index_count = static_cast<uint32_t>(g.indices.size());
        op.base_vertex = g.base_vertex;
        op.translate[0] = translation.x;
        op.translate[1] = translation.y;
        op.transform = transform_;
        return op;
    }

    ZrGpuDevice *gpu_;
    uint64_t build_ = 0;
    std::vector<Dead> dead_;
    std::vector<ZrGpuStyledVertex> vertices_;
    std::vector<uint32_t> indices_;
    std::vector<ZrGpuStyledOp> ops_;
    std::vector<float> transforms_;
    std::vector<ZrGpuStyledFilter> filters_;
    std::vector<ZrGpuStyledGradient> gradients_;
    ZrGpuStyledList list_ = {};
    bool scissor_ = false, clip_ = false;
    Rml::Rectanglei scissor_rect_ = Rml::Rectanglei::FromSize({0, 0});
    uint32_t transform_ = 0;
    uint64_t layers_ = 1;
};

int g_contexts = 0;
SystemInterface *g_system = nullptr;

} // namespace

struct Zui {
    Recorder *recorder = nullptr;
    Rml::Context *context = nullptr;
};

Zui *zui_create(ZrGpuDevice *gpu, int width, int height) {
    if (!gpu)
        return nullptr;
    if (g_contexts == 0) {
        g_system = new SystemInterface;
        Rml::SetSystemInterface(g_system);
        if (!Rml::Initialise()) {
            zlog_write(log_channel(), ZLOG_ERROR, "RmlUi did not start");
            delete g_system;
            g_system = nullptr;
            return nullptr;
        }
    }
    Zui *ui = new Zui;
    ui->recorder = new Recorder(gpu);
    static int next = 0;
    const std::string name = "zui" + std::to_string(next++);
    ui->context = Rml::CreateContext(name, Rml::Vector2i(std::max(width, 1), std::max(height, 1)), ui->recorder);
    if (!ui->context) {
        delete ui->recorder;
        delete ui;
        if (g_contexts == 0) {
            Rml::Shutdown();
            delete g_system;
            g_system = nullptr;
        }
        return nullptr;
    }
    g_contexts++;
    return ui;
}

void zui_destroy(Zui *ui) {
    if (!ui)
        return;
    Rml::RemoveContext(ui->context->GetName());
    g_contexts--;
    if (g_contexts == 0) {
        /* RmlUi frees the fonts' textures through the render interfaces as it stops. */
        Rml::Shutdown();
        zp_set_cursor(ZP_CURSOR_DEFAULT);
        delete g_system;
        g_system = nullptr;
    }
    delete ui->recorder;
    delete ui;
}

int zui_load_font(const char *path, const char *family, int weight, bool fallback) {
    if (g_contexts == 0 || !path)
        return Z_ERROR_UNSUPPORTED;
    const bool loaded = family ? Rml::LoadFontFace(path, family, Rml::Style::FontStyle::Normal,
                                                   static_cast<Rml::Style::FontWeight>(weight), fallback)
                               : Rml::LoadFontFace(path, fallback);
    return loaded ? Z_OK : Z_ERROR_IO;
}

void zui_trim(Zui *ui) {
    if (!ui)
        return;
    Rml::ReleaseFontResources();
    Rml::ReleaseTextures();
    ui->recorder->trim();
}

void zui_resize(Zui *ui, int width, int height) {
    if (ui)
        ui->context->SetDimensions(Rml::Vector2i(std::max(width, 1), std::max(height, 1)));
}

int zui_event(Zui *ui, const ZpEvent *event) {
    if (!ui || !event)
        return 0;
    Rml::Context *c = ui->context;
    switch (event->type) {
    case ZP_EVENT_MOUSE_MOVE: c->ProcessMouseMove(static_cast<int>(event->x), static_cast<int>(event->y), 0); break;
    case ZP_EVENT_MOUSE_BUTTON: {
        if (event->native || event->x != 0.0f || event->y != 0.0f)
            c->ProcessMouseMove(static_cast<int>(event->x), static_cast<int>(event->y), 0);
        /* RmlUi counts the buttons left, right, middle. */
        const int button = event->a == 1 ? 0 : event->a == 3 ? 1 : event->a == 2 ? 2 : event->a - 1;
        if (event->b)
            c->ProcessMouseButtonDown(button, 0);
        else
            c->ProcessMouseButtonUp(button, 0);
        break;
    }
    case ZP_EVENT_MOUSE_WHEEL: c->ProcessMouseWheel(Rml::Vector2f(-event->x, -event->y), 0); break;
    case ZP_EVENT_TEXT: c->ProcessTextInput(Rml::String(event->text)); break;
    default: return 0;
    }
    return c->GetHoverElement() && c->GetHoverElement() != c->GetRootElement() ? 1 : 0;
}

const ZrGpuStyledList *zui_build(Zui *ui) {
    if (!ui)
        return nullptr;
    ui->recorder->begin_build();
    ui->context->Update();
    ui->context->Render();
    return ui->recorder->list();
}

void *zui_rml_context(Zui *ui) {
    return ui ? ui->context : nullptr;
}

bool zui_takes_bc7(void) {
    return zr_gpu_has_bc7(g_gpu);
}

void zui_next_texture_bc7(const void *blocks, int width, int height) {
    g_next_blocks = blocks;
    g_next_width = width;
    g_next_height = height;
}

void zui_set_gpu(Zui *ui, ZrGpuDevice *gpu) {
    if (!ui)
        return;
    zui_trim(ui);
    ui->recorder->set_gpu(gpu);
}
