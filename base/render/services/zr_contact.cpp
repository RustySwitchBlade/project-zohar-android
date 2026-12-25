/* The contact shadows (zr_contact.h): two image passes of the device layer (zr_gpu.h) with their
 * programs from contact.wgsl. The trace runs at half the target's size, the last pass at its full size
 * filters it and reads the shadow map as the lit draws do. */
#include "zr_contact.h"

#include "zohar/zlog.h"
#include "zohar/zr_views.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

extern const char zr_gpu_shader_contact[];

namespace zr_contact {

namespace {

int log_channel() {
    static int channel = zlog_channel("render.contact");
    return channel;
}

/* The entries of the table on each of its rows (TABLE_ROW of contact.wgsl). */
const int kTableRow = 1024;

} // namespace

std::string program_source(const char *name) {
    const std::string all = zr_gpu_shader_contact;
    const std::string marker = "// ---- program ";
    const std::string shared_marker = "// ---- shared ";
    auto next_section = [&](size_t from) {
        const size_t a = all.find(marker, from);
        const size_t b = all.find(shared_marker, from);
        return std::min(a, b);
    };
    const size_t first = next_section(0);
    const size_t at = all.find(marker + name + "\n");
    if (first == std::string::npos || at == std::string::npos)
        return std::string();
    size_t end = next_section(at + marker.size());
    if (end == std::string::npos)
        end = all.size();
    std::string out = all.substr(0, first);
    if (std::strncmp(name, "contact_apply", 13) == 0) {
        const size_t shared = all.find(shared_marker + "contact_shadow\n");
        if (shared != std::string::npos) {
            size_t shared_end = next_section(shared + shared_marker.size());
            if (shared_end == std::string::npos)
                shared_end = all.size();
            out += all.substr(shared, shared_end - shared);
        }
    }
    out += all.substr(at, end - at);
    return out;
}

std::vector<Receiver> receiver_table(const std::vector<uint32_t> &words) {
    std::vector<Receiver> all;
    all.reserve(words.size() / 4);
    for (size_t i = 0; i + 4 <= words.size(); i += 4) {
        Receiver r;
        r.key = static_cast<uint64_t>(words[i]) | (static_cast<uint64_t>(words[i + 1]) << 32);
        r.owner = words[i + 2];
        r.flags = words[i + 3];
        if (r.key != 0)
            all.push_back(r);
    }
    std::stable_sort(all.begin(), all.end(), [](const Receiver &a, const Receiver &b) { return a.key < b.key; });
    std::vector<Receiver> table;
    for (const Receiver &r : all) {
        if (!table.empty() && table.back().key == r.key) {
            if (table.back().owner != r.owner)
                table.back().owner = 0;
            continue;
        }
        table.push_back(r);
    }
    return table;
}

std::vector<uint32_t> table_texels(const std::vector<Receiver> &table, int *height) {
    const int rows = std::max(1, static_cast<int>((table.size() + kTableRow - 1) / kTableRow));
    std::vector<uint32_t> texels(static_cast<size_t>(rows) * kTableRow * 4, 0u);
    for (size_t i = 0; i < table.size(); i++) {
        uint32_t *t = &texels[i * 4];
        t[0] = static_cast<uint32_t>(table[i].key);
        t[1] = static_cast<uint32_t>(table[i].key >> 32);
        t[2] = table[i].owner;
        t[3] = table[i].flags;
    }
    if (height)
        *height = rows;
    return texels;
}

struct State {
    bool tried = false;
    bool packed_tried = false;
    bool apply_tried[2] = {}, apply_packed_tried[2] = {};
    ZrGpuImageProgram *trace = nullptr, *apply[2] = {};
    ZrGpuImageProgram *trace_packed = nullptr, *apply_packed[2] = {};
    ZrGpuTexture *traced = nullptr, *table = nullptr;
};

State *create() {
    return new State();
}

namespace {

void free_texture(ZrGpuDevice *gpu, ZrGpuTexture *&t) {
    zr_gpu_texture_destroy(gpu, t);
    t = nullptr;
}

/* A texture of the passes, made again when its size changes. */
ZrGpuTexture *sized(ZrGpuDevice *gpu, ZrGpuTexture *&t, int width, int height, int format, int usage) {
    width = std::max(width, 1);
    height = std::max(height, 1);
    if (t) {
        int w = 0, h = 0;
        zr_gpu_texture_size(t, &w, &h);
        if (w == width && h == height)
            return t;
        zr_gpu_texture_destroy(gpu, t);
    }
    t = zr_gpu_texture_try_create(gpu, width, height, format, usage);
    return t;
}

ZrGpuImageProgram *make_program(ZrGpuDevice *gpu, const char *name, int format, int blend,
                                std::initializer_list<int> inputs, bool shadowed) {
    const std::string source = program_source(name);
    const std::vector<int> kinds(inputs);
    ZrGpuImageProgram *p = nullptr;
    if (!source.empty())
        p = shadowed ? zr_gpu_image_program_create_shadowed(gpu, source.c_str(), name, format, blend, kinds.data(),
                                                            static_cast<int>(kinds.size()), ZR_GPU_TIMED_CONTACT)
                     : zr_gpu_image_program_create(gpu, source.c_str(), name, format, blend, kinds.data(),
                                                   static_cast<int>(kinds.size()), ZR_GPU_TIMED_CONTACT);
    if (!p)
        zlog_write(log_channel(), ZLOG_WARN, "the pass %s of the contact shadows cannot be made", name);
    return p;
}

/* The rows of the matrix from a camera to the world: the inverse of its view matrix, whose element of
 * row i and column j is view[4 j + i], three rows of four. False when it has none. */
bool camera_to_world(const ZrViewCamera &camera, float rows[12]) {
    const float *v = camera.view;
    double a[3][3], inverse[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            a[i][j] = v[j * 4 + i];
    const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                       a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                       a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (!(std::fabs(det) > 1e-12))
        return false;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            const int i1 = (j + 1) % 3, i2 = (j + 2) % 3, j1 = (i + 1) % 3, j2 = (i + 2) % 3;
            inverse[i][j] = (a[i1][j1] * a[i2][j2] - a[i1][j2] * a[i2][j1]) / det;
        }
    for (int i = 0; i < 3; i++) {
        double t = 0.0;
        for (int j = 0; j < 3; j++) {
            rows[i * 4 + j] = static_cast<float>(inverse[i][j]);
            t += inverse[i][j] * v[12 + j];
        }
        rows[i * 4 + 3] = static_cast<float>(-t);
    }
    return true;
}

void ensure_programs(ZrGpuDevice *gpu, State *s, int target_fmt, bool packed) {
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    if (packed) {
        if (!s->packed_tried) {
            s->packed_tried = true;
            s->trace_packed = make_program(gpu, "contact_trace_packed", ZR_GPU_FORMAT_RG16F, ZR_GPU_IMAGE_REPLACE,
                                           {ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UINT}, false);
        }
        if (!s->apply_packed_tried[fmt_idx]) {
            s->apply_packed_tried[fmt_idx] = true;
            s->apply_packed[fmt_idx] =
                make_program(gpu, "contact_apply_packed", target_fmt, ZR_GPU_IMAGE_MULTIPLY,
                             {ZR_GPU_IMAGE_FLOAT, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UINT, ZR_GPU_IMAGE_UNFILTERED,
                              ZR_GPU_IMAGE_UNFILTERED},
                             true);
        }
    } else {
        if (!s->tried) {
            s->tried = true;
            s->trace = make_program(gpu, "contact_trace", ZR_GPU_FORMAT_RG16F, ZR_GPU_IMAGE_REPLACE,
                                    {ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UINT, ZR_GPU_IMAGE_UINT}, false);
        }
        if (!s->apply_tried[fmt_idx]) {
            s->apply_tried[fmt_idx] = true;
            s->apply[fmt_idx] =
                make_program(gpu, "contact_apply", target_fmt, ZR_GPU_IMAGE_MULTIPLY,
                             {ZR_GPU_IMAGE_FLOAT, ZR_GPU_IMAGE_DEPTH, ZR_GPU_IMAGE_UINT, ZR_GPU_IMAGE_UINT,
                              ZR_GPU_IMAGE_UNFILTERED, ZR_GPU_IMAGE_UNFILTERED},
                             true);
        }
    }
}

} // namespace

int prepare(ZrGpuDevice *gpu, State *s, int target_format, bool packed) {
    if (!gpu || !s)
        return 0;
    const int before = zr_gpu_image_program_count(gpu);
    ensure_programs(gpu, s, target_format, packed);
    return zr_gpu_image_program_count(gpu) - before;
}

void release(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    free_texture(gpu, s->traced);
    free_texture(gpu, s->table);
}

void destroy(ZrGpuDevice *gpu, State *s) {
    if (!s)
        return;
    release(gpu, s);
    for (ZrGpuImageProgram *p :
         {s->trace, s->apply[0], s->apply[1], s->trace_packed, s->apply_packed[0], s->apply_packed[1]})
        zr_gpu_image_program_destroy(gpu, p);
    delete s;
}

bool run(ZrGpuDevice *gpu, State *s, const Inputs &in) {
    if (!gpu || !s || !in.target || !in.depth || (!in.contact_ids && !in.ids) || !in.shadow || in.width <= 0 ||
        in.height <= 0)
        return false;
    const zr_shadow::Frame &shadow = *in.shadow;
    const bool packed = in.contact_ids != nullptr;
    if (!shadow.contact || shadow.cascades <= 0 ||
        (packed ? !shadow.has_contact_receivers : shadow.receivers.empty()))
        return false;
    const ZrViewParams &view = in.view;
    const ZrViewCamera &camera = view.camera;
    ZrViewDepthMapping mapping;
    if (!(camera.flags & ZR_VIEW_CAMERA_VALID) || !(camera.guard > 0.0f) || !(camera.tan_half_fov > 0.0f) ||
        !zr_views_depth_mapping(view.clip_matrix, view.screen_scale[2], view.screen_offset[2], &mapping) ||
        !mapping.linear)
        return false;
    const int target_fmt = zr_gpu_texture_format(in.target);
    const int fmt_idx = target_fmt == ZR_GPU_FORMAT_RGBA16F ? 1 : 0;
    ensure_programs(gpu, s, target_fmt, packed);
    if (packed) {
        if (!s->trace_packed || !s->apply_packed[fmt_idx])
            return false;
    } else {
        if (!s->trace || !s->apply[fmt_idx])
            return false;
    }
    float to_world[12];
    if (!camera_to_world(camera, to_world))
        return false;

    const int base_h = in.base_height > 0 ? in.base_height : in.height;
    const int step = std::max(
        2, static_cast<int>(std::lround(2.0 * static_cast<double>(in.height) / static_cast<double>(base_h))));
    const int hw = (in.width + step - 1) / step, hh = (in.height + step - 1) / step;
    const int usage = ZR_GPU_USAGE_TARGET | ZR_GPU_USAGE_SAMPLED;
    ZrGpuTexture *traced = sized(gpu, s->traced, hw, hh, ZR_GPU_FORMAT_RG16F, usage);
    if (!traced)
        return false;
    ZrGpuTexture *table_texture = nullptr;
    size_t table_count = 0;
    if (packed) {
        if (s->table)
            free_texture(gpu, s->table);
    } else {
        /* The receivers' table. */
        const std::vector<Receiver> table = receiver_table(shadow.receivers);
        if (table.empty())
            return false;
        table_count = table.size();
        int rows = 0;
        const std::vector<uint32_t> texels = table_texels(table, &rows);
        table_texture = sized(gpu, s->table, kTableRow * 2, rows, ZR_GPU_FORMAT_RG32UI,
                              ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        if (!table_texture)
            return false;
        zr_gpu_texture_write_packed(gpu, table_texture, 0, 0, kTableRow * 2, rows, texels.data());
    }

    /* The view's projection in pixels of the target: its centre and the size of a pixel at distance 1
     * along each axis, from its visible window in the drawing space, and its region there within its
     * scissor. */
    const float to_x = static_cast<float>(in.width) / static_cast<float>(in.space_width);
    const float to_y = static_cast<float>(in.height) / static_cast<float>(ZR_GAME_HEIGHT);
    const float half_x = std::fabs(view.screen_scale[0]) / zr_view_guard(&camera, 0) * to_x;
    const float half_y = std::fabs(view.screen_scale[1]) / camera.guard * to_y;
    if (!(half_x > 0.0f && half_y > 0.0f))
        return false;
    const float centre_x = (view.screen_offset[0] - view.draw_origin[0]) * to_x;
    const float centre_y = (view.screen_offset[1] - view.draw_origin[1]) * to_y;
    const float pixel_x = camera.tan_half_fov * camera.aspect / half_x;
    const float pixel_y = camera.tan_half_fov / half_y;
    float region[4] = {centre_x - half_x, centre_y - half_y, centre_x + half_x, centre_y + half_y};
    if (view.scissor[2] > 0 && view.scissor[3] > 0) {
        region[0] = std::max(region[0], view.scissor[0] * to_x);
        region[1] = std::max(region[1], view.scissor[1] * to_y);
        region[2] = std::min(region[2], (view.scissor[0] + view.scissor[2]) * to_x);
        region[3] = std::min(region[3], (view.scissor[1] + view.scissor[3]) * to_y);
    }
    region[0] = std::max(region[0], 0.0f);
    region[1] = std::max(region[1], 0.0f);
    region[2] = std::min(region[2], static_cast<float>(in.width));
    region[3] = std::min(region[3], static_cast<float>(in.height));
    /* The direction toward the light of the shadow maps, in the camera's axes (the view matrix's
     * rotation). */
    const float *d = shadow.receive.direction;
    const float *v = camera.view;
    float light[3];
    for (int i = 0; i < 3; i++)
        light[i] = v[i] * d[0] + v[4 + i] * d[1] + v[8 + i] * d[2];
    const float light_length = std::sqrt(light[0] * light[0] + light[1] * light[1] + light[2] * light[2]);
    if (!(light_length > 0.0f))
        return false;
    for (float &c : light)
        c /= light_length;

    float t[64] = {};
    t[0] = mapping.k;
    t[1] = mapping.c;
    t[2] = static_cast<float>(in.width);
    t[3] = static_cast<float>(in.height);
    t[4] = centre_x;
    t[5] = centre_y;
    t[6] = pixel_x;
    t[7] = pixel_y;
    t[8] = light[0];
    t[9] = light[1];
    t[10] = light[2];
    t[11] = shadow.contact_length;
    t[12] = shadow.contact_length * kCharacterShare;
    t[13] = kThickness;
    t[14] = static_cast<float>(kSteps);
    t[15] = kLongest * static_cast<float>(in.height);
    for (int k = 0; k < 4; k++)
        t[16 + k] = region[k];
    t[20] = std::fabs(mapping.k);
    t[21] = static_cast<float>(table_count);
    t[22] = static_cast<float>(step);
    if (packed) {
        ZrGpuTexture *trace_inputs[2] = {in.depth, in.contact_ids};
        zr_gpu_image_pass(gpu, s->trace_packed, traced, trace_inputs, t, sizeof(t));
    } else {
        ZrGpuTexture *trace_inputs[3] = {in.depth, in.ids, table_texture};
        zr_gpu_image_pass(gpu, s->trace, traced, trace_inputs, t, sizeof(t));
    }

    float a[64] = {};
    a[0] = mapping.k;
    a[1] = mapping.c;
    a[2] = shadow.contact_strength;
    a[3] = in.dither ? 1.0f : 0.0f;
    a[4] = centre_x;
    a[5] = centre_y;
    a[6] = pixel_x;
    a[7] = pixel_y;
    std::memcpy(&a[8], to_world, sizeof(to_world));
    const int key = std::clamp(shadow.light_key, 0, 2);
    for (int i = 0; i < 3; i++)
        a[20 + i] = shadow.light_direction[key][i];
    a[23] = shadow.receive.darkness;
    for (int j = 0; j < 3; j++) {
        float length = 0.0f;
        for (int i = 0; i < 3; i++)
            length += shadow.light_direction[j][i] * shadow.light_direction[j][i];
        length = length > 0.0f ? 1.0f / std::sqrt(length) : 0.0f;
        for (int i = 0; i < 3; i++) {
            a[24 + j * 4 + i] = shadow.light_direction[j][i] * length;
            a[36 + j * 4 + i] = shadow.light_color[j][i];
        }
    }
    for (int i = 0; i < 3; i++)
        a[48 + i] = shadow.light_ambient[i];
    a[51] = static_cast<float>(table_count);
    a[52] = static_cast<float>(key);
    /* The debug view (ZOHAR_CONTACT_VIEW=1): the receivers and the shadow found, in place of the
     * shadow. */
    static const bool debug_view = [] {
        const char *v = std::getenv("ZOHAR_CONTACT_VIEW");
        return v && v[0] == '1';
    }();
    a[53] = debug_view ? 1.0f : 0.0f;
    /* The occlusion's factor, or in its place a texture the pass does not read. */
    const bool occluded = in.occlusion && in.occlusion_distance;
    a[54] = occluded ? 1.0f : 0.0f;
    a[55] = static_cast<float>(step);
    auto draw = [&](ZrGpuImageProgram *program, ZrGpuTexture *const *inputs, int count) {
        if (!in.later)
            return zr_gpu_image_pass(gpu, program, in.target, inputs, a, sizeof(a));
        in.later->program = program;
        std::copy(inputs, inputs + count, in.later->inputs);
        std::memcpy(in.later->params, a, sizeof(a));
        return true;
    };
    if (packed) {
        ZrGpuTexture *apply_inputs[5] = {traced, in.depth, in.contact_ids, occluded ? in.occlusion : traced,
                                         occluded ? in.occlusion_distance : traced};
        return draw(s->apply_packed[fmt_idx], apply_inputs, 5);
    }
    ZrGpuTexture *apply_inputs[6] = {traced, in.depth, in.ids, table_texture, occluded ? in.occlusion : traced,
                                     occluded ? in.occlusion_distance : traced};
    return draw(s->apply[fmt_idx], apply_inputs, 6);
}

} // namespace zr_contact
