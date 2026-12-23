/* Image replacement: the lookup of the pictures that replace a twin's images by the game path of the
 * twin's file and the image's index, and the dump of the pictures. See zr_image_update_twin in
 * zohar/zr.h and zr_replace.h. */
#include "zr_replace.h"

#include "zr_dds.h"
#include "zohar/zlog.h"
#include "zohar/zmod.h"
#include "zohar/zr.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

/* The coder of the pictures: stb's, kept to this file (the program and the tools have their own copies). */
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

namespace {

/* The longest side of a replacement, the side every card takes. */
const int kMaxSide = 8192;

int log_channel() {
    static const int channel = zlog_channel("render.textures");
    return channel;
}

/* The file system's name of a picture: the twin's path, a backslash and the picture's name. */
std::string picture_key(const ZrTwinImage &twin) {
    char name[ZR_TWIN_IMAGE_NAME_CHARS];
    zr_twin_image_name(twin.index, name);
    return std::string(twin.path) + ZMOD_FORMS_SUFFIX "\\" + name;
}

/* The stem of a picture key without its .png extension ("<path>.edit\NN.png" -> "<path>.edit\NN"). */
std::string picture_stem(const std::string &base_key) {
    const size_t stem = base_key.size() >= 4 ? base_key.size() - 4 : base_key.size();
    return base_key.substr(0, stem);
}

/* Chooses between <stem>.dds and <stem>.png by mount priority (highest mount wins; .dds wins on
 * equal priority). Returns empty string when neither exists in files. */
std::string resolve_key(ZfsSystem *files, const std::string &stem, bool try_png, bool try_dds, bool *is_dds_out) {
    int png_prio = 0, dds_prio = 0;
    const std::string png_key = try_png ? stem + ".png" : std::string();
    const std::string dds_key = try_dds ? stem + ".dds" : std::string();
    const bool has_png = try_png && zfs_mount_priority(files, png_key.c_str(), &png_prio);
    const bool has_dds = try_dds && zfs_mount_priority(files, dds_key.c_str(), &dds_prio);
    if (!has_png && !has_dds)
        return std::string();
    if (has_dds && (!has_png || dds_prio >= png_prio)) {
        if (is_dds_out)
            *is_dds_out = true;
        return dds_key;
    }
    if (is_dds_out)
        *is_dds_out = false;
    return png_key;
}

} // namespace

namespace zr_replace {

struct State {
    std::mutex mutex;
    ZfsSystem *files = nullptr;
    bool has_png = false;       /* a mount above the game's packs holds a .png file */
    bool has_dds = false;       /* a mount above the game's packs holds a .dds file */
    bool lookups = false;       /* has_png || has_dds */
    bool has_n_png = false;     /* a mount holds a *_n.png normal map */
    bool has_n_dds = false;     /* a mount holds a *_n.dds normal map */
    bool has_r_png = false;     /* a mount holds a *_r.png roughness map */
    bool has_r_dds = false;     /* a mount holds a *_r.dds roughness map */
    bool has_m_png = false;     /* a mount holds a *_m.png metallic map */
    bool has_m_dds = false;     /* a mount holds a *_m.dds metallic map */
    bool has_orm_png = false;   /* a mount holds a *_orm.png packed ORM map */
    bool has_orm_dds = false;   /* a mount holds a *_orm.dds packed ORM map */
    bool has_h_png = false;     /* a mount holds a *_h.png height map */
    bool has_h_dds = false;     /* a mount holds a *_h.dds height map */
    std::atomic<bool> is_active{false};
    std::atomic<bool> has_pbr{false};
    std::filesystem::path dump; /* the dump's folder, empty for none */
    std::unordered_set<std::string> dumped;
    /* The replacements in use by name, the names that have none (whole picture or individual
     * companion stems missing or refused), and diffuse keys missing/refused where companions exist. */
    std::unordered_map<std::string, std::weak_ptr<const Picture>> found;
    std::unordered_set<std::string> none;
    std::unordered_set<std::string> base_none;
    bool unnamed_told = false; /* the log said once that an image without a path is left alone */
};

State *create() {
    return new State();
}

void destroy(State *s) {
    delete s;
}

void set_files(State *s, ZfsSystem *files) {
    const bool has_png = files && zfs_has_extension(files, ".png", ZFS_OVERRIDE_PRIORITY);
    const bool has_dds = files && zfs_has_extension(files, ".dds", ZFS_OVERRIDE_PRIORITY);
    const bool lookups = has_png || has_dds;
    const bool has_n_png = has_png && zfs_has_extension(files, "_n.png", ZFS_OVERRIDE_PRIORITY);
    const bool has_n_dds = has_dds && zfs_has_extension(files, "_n.dds", ZFS_OVERRIDE_PRIORITY);
    const bool has_r_png = has_png && zfs_has_extension(files, "_r.png", ZFS_OVERRIDE_PRIORITY);
    const bool has_r_dds = has_dds && zfs_has_extension(files, "_r.dds", ZFS_OVERRIDE_PRIORITY);
    const bool has_m_png = has_png && zfs_has_extension(files, "_m.png", ZFS_OVERRIDE_PRIORITY);
    const bool has_m_dds = has_dds && zfs_has_extension(files, "_m.dds", ZFS_OVERRIDE_PRIORITY);
    const bool has_orm_png = has_png && zfs_has_extension(files, "_orm.png", ZFS_OVERRIDE_PRIORITY);
    const bool has_orm_dds = has_dds && zfs_has_extension(files, "_orm.dds", ZFS_OVERRIDE_PRIORITY);
    const bool has_h_png = has_png && zfs_has_extension(files, "_h.png", ZFS_OVERRIDE_PRIORITY);
    const bool has_h_dds = has_dds && zfs_has_extension(files, "_h.dds", ZFS_OVERRIDE_PRIORITY);
    std::lock_guard<std::mutex> lock(s->mutex);
    s->files = files;
    s->has_png = has_png;
    s->has_dds = has_dds;
    s->lookups = lookups;
    s->has_n_png = has_n_png;
    s->has_n_dds = has_n_dds;
    s->has_r_png = has_r_png;
    s->has_r_dds = has_r_dds;
    s->has_m_png = has_m_png;
    s->has_m_dds = has_m_dds;
    s->has_orm_png = has_orm_png;
    s->has_orm_dds = has_orm_dds;
    s->has_h_png = has_h_png;
    s->has_h_dds = has_h_dds;
    s->has_pbr.store(has_n_png || has_n_dds || has_r_png || has_r_dds || has_m_png || has_m_dds || has_orm_png ||
                         has_orm_dds || has_h_png || has_h_dds,
                     std::memory_order_release);
    s->is_active.store(lookups || !s->dump.empty(), std::memory_order_release);
    s->found.clear();
    s->none.clear();
    s->base_none.clear();
    zlog_write(log_channel(), ZLOG_INFO,
               lookups ? "image replacements: looked up by path" : "image replacements: none mounted");
}

void set_dump(State *s, const char *folder) {
    std::lock_guard<std::mutex> lock(s->mutex);
    s->dump.clear();
    s->dumped.clear();
    if (folder && *folder) {
        s->dump = folder;
        zlog_write(log_channel(), ZLOG_INFO, "the images of the twins are dumped to %s", folder);
    }
    s->is_active.store(s->lookups || !s->dump.empty(), std::memory_order_release);
}

bool active(const State *s) {
    return s && s->is_active.load(std::memory_order_acquire);
}

bool has_pbr_maps(const State *s) {
    return s && s->has_pbr.load(std::memory_order_acquire);
}

namespace {

/* Total RGBA8 byte size for a mip chain of `levels` starting at width x height. */
size_t rgba_chain_bytes(int width, int height, int levels) {
    size_t total = 0;
    for (int l = 0; l < levels; l++)
        total += static_cast<size_t>(std::max(width >> l, 1)) * static_cast<size_t>(std::max(height >> l, 1)) * 4;
    return total;
}

/* The replacement named name (PNG or DDS), or null when no mount holds one or it is refused (with a log line). */
std::shared_ptr<Picture> load_diffuse(ZfsSystem *files, const std::string &name, bool is_dds, int width, int height,
                                      bool keeps) {
    ZfsFile *file = zfs_open(files, name.c_str());
    if (!file)
        return nullptr;
    const int64_t size = zfs_size(file);
    std::vector<uint8_t> bytes(size > 0 && size < (int64_t(1) << 31) ? static_cast<size_t>(size) : 0);
    const int read = bytes.empty() ? Z_ERROR_FORMAT : zfs_read(file, 0, bytes.data(), size);
    zfs_close(file);
    char text[160] = "";
    const char *why = nullptr;
    if (read != Z_OK) {
        why = is_dds ? "it is not a DDS picture" : "it is not a PNG picture";
    } else if (is_dds != zr_dds::is_dds(bytes.data(), bytes.size())) {
        why = is_dds ? "it is not a DDS picture" : "it is not a PNG picture";
    } else if (zr_image_check_replacement(bytes.data(), bytes.size(), width, height, nullptr, text, sizeof(text)) !=
               Z_OK) {
        why = text[0] ? text : (is_dds ? "it is not a DDS picture" : "it is not a PNG picture");
    }
    if (why) {
        zlog_write(log_channel(), ZLOG_WARN, "the image replacement %s is refused: %s", name.c_str(), why);
        return nullptr;
    }
    if (is_dds) {
        zr_dds::Info info;
        if (!zr_dds::parse(bytes.data(), bytes.size(), kMaxSide, &info, text, sizeof(text))) {
            zlog_write(log_channel(), ZLOG_WARN, "the image replacement %s is refused: %s", name.c_str(), text);
            return nullptr;
        }
        auto picture = std::make_shared<Picture>();
        picture->width = info.width;
        picture->height = info.height;
        picture->scale = info.width / width;
        picture->mip_levels = info.mip_count;
        const uint8_t *payload = bytes.data() + info.data_offset;
        if (zr_dds::is_compressed(info.format) && (info.width % 4 == 0) && (info.height % 4 == 0)) {
            picture->gpu_format = zr_dds::gpu_format(info.format);
            picture->alpha_norm = !keeps;
            picture->compressed.assign(payload, payload + info.data_size);
        } else {
            picture->gpu_format = ZR_GPU_FORMAT_RGBA8;
            picture->alpha_norm = false;
            picture->rgba.resize(rgba_chain_bytes(info.width, info.height, info.mip_count));
            size_t at = 0;
            for (int l = 0; l < info.mip_count; l++) {
                const int lw = std::max(info.width >> l, 1);
                const int lh = std::max(info.height >> l, 1);
                if (!zr_dds::decode_level_rgba(info, payload, l, false, picture->rgba.data() + at)) {
                    zlog_write(log_channel(), ZLOG_WARN, "the image replacement %s is refused: it cannot be decoded",
                               name.c_str());
                    return nullptr;
                }
                at += static_cast<size_t>(lw) * static_cast<size_t>(lh) * 4;
            }
            for (size_t i = 3; i < picture->rgba.size(); i += 4)
                picture->rgba[i] = zr_image_alpha_from_png(picture->rgba[i], keeps);
        }
        return picture;
    }
    const int length = static_cast<int>(bytes.size());
    int w = 0, h = 0, channels = 0;
    uint8_t *pixels = stbi_load_from_memory(bytes.data(), length, &w, &h, &channels, 4);
    if (!pixels) {
        zlog_write(log_channel(), ZLOG_WARN, "the image replacement %s is refused: it cannot be decoded", name.c_str());
        return nullptr;
    }
    auto picture = std::make_shared<Picture>();
    picture->width = w;
    picture->height = h;
    picture->scale = w / width;
    picture->rgba.assign(pixels, pixels + static_cast<size_t>(w) * h * 4);
    stbi_image_free(pixels);
    for (size_t i = 3; i < picture->rgba.size(); i += 4)
        picture->rgba[i] = zr_image_alpha_from_png(picture->rgba[i], keeps);
    return picture;
}

/* A linear companion PBR data map (PNG or DDS) named name, with alpha preserved verbatim (no PS2
 * 0..128 alpha remapping), or null when no mount holds one or it is refused (with a log line). */
std::shared_ptr<Picture> load_companion_file(ZfsSystem *files, const std::string &name, bool is_dds, int width,
                                             int height, bool is_normal, bool single_channel) {
    ZfsFile *file = zfs_open(files, name.c_str());
    if (!file)
        return nullptr;
    const int64_t size = zfs_size(file);
    std::vector<uint8_t> bytes(size > 0 && size < (int64_t(1) << 31) ? static_cast<size_t>(size) : 0);
    const int read = bytes.empty() ? Z_ERROR_FORMAT : zfs_read(file, 0, bytes.data(), size);
    zfs_close(file);
    char text[160] = "";
    if (read != Z_OK) {
        std::snprintf(text, sizeof(text), "%s", is_dds ? "it is not a DDS picture" : "it is not a PNG picture");
    } else if (is_dds != zr_dds::is_dds(bytes.data(), bytes.size())) {
        std::snprintf(text, sizeof(text), "%s", is_dds ? "it is not a DDS picture" : "it is not a PNG picture");
    } else if (zr_image_check_companion(bytes.data(), bytes.size(), width, height, nullptr, text, sizeof(text)) !=
               Z_OK) {
        if (!text[0])
            std::snprintf(text, sizeof(text), "%s", is_dds ? "it is not a DDS picture" : "it is not a PNG picture");
    }
    if (text[0]) {
        zlog_write(log_channel(), ZLOG_WARN, "the companion map %s is refused: %s", name.c_str(), text);
        return nullptr;
    }
    if (is_dds) {
        zr_dds::Info info;
        if (!zr_dds::parse(bytes.data(), bytes.size(), kMaxSide, &info, text, sizeof(text))) {
            zlog_write(log_channel(), ZLOG_WARN, "the companion map %s is refused: %s", name.c_str(), text);
            return nullptr;
        }
        auto picture = std::make_shared<Picture>();
        picture->width = info.width;
        picture->height = info.height;
        picture->scale = info.width / width;
        const uint8_t *payload = bytes.data() + info.data_offset;
        if (is_normal && zr_dds::is_compressed(info.format) && info.format != zr_dds::Format::BC4 &&
            (info.width % 4 == 0) && (info.height % 4 == 0)) {
            picture->gpu_format = zr_dds::gpu_format(info.format);
            picture->mip_levels = info.mip_count;
            picture->compressed.assign(payload, payload + info.data_size);
        } else if (single_channel && info.format == zr_dds::Format::BC4 && (info.width % 4 == 0) &&
                   (info.height % 4 == 0)) {
            /* Keep raw BC4 blocks + pre-baked mips so _r/_m can interleave directly into BC5 on GPU. */
            picture->gpu_format = ZR_GPU_FORMAT_BC4;
            picture->mip_levels = info.mip_count;
            picture->channels = 1;
            picture->compressed.assign(payload, payload + info.data_size);
        } else if (single_channel) {
            picture->gpu_format = ZR_GPU_FORMAT_RGBA8;
            picture->mip_levels = 1;
            picture->channels = 1;
            picture->rgba.resize(static_cast<size_t>(info.width) * static_cast<size_t>(info.height));
            if (!zr_dds::decode_level_r8(info, payload, 0, picture->rgba.data())) {
                zlog_write(log_channel(), ZLOG_WARN, "the companion map %s is refused: it cannot be decoded",
                           name.c_str());
                return nullptr;
            }
        } else {
            const int decode_mips = is_normal ? info.mip_count : 1;
            picture->gpu_format = ZR_GPU_FORMAT_RGBA8;
            picture->mip_levels = decode_mips;
            picture->rgba.resize(rgba_chain_bytes(info.width, info.height, decode_mips));
            size_t at = 0;
            for (int l = 0; l < decode_mips; l++) {
                const int lw = std::max(info.width >> l, 1);
                const int lh = std::max(info.height >> l, 1);
                if (!zr_dds::decode_level_rgba(info, payload, l, is_normal, picture->rgba.data() + at)) {
                    zlog_write(log_channel(), ZLOG_WARN, "the companion map %s is refused: it cannot be decoded",
                               name.c_str());
                    return nullptr;
                }
                at += static_cast<size_t>(lw) * static_cast<size_t>(lh) * 4;
            }
        }
        return picture;
    }
    const int length = static_cast<int>(bytes.size());
    int w = 0, h = 0, channels = 0;
    const int req_ch = single_channel ? 1 : 4;
    uint8_t *pixels = stbi_load_from_memory(bytes.data(), length, &w, &h, &channels, req_ch);
    if (!pixels) {
        zlog_write(log_channel(), ZLOG_WARN, "the companion map %s is refused: it cannot be decoded", name.c_str());
        return nullptr;
    }
    auto picture = std::make_shared<Picture>();
    picture->width = w;
    picture->height = h;
    picture->scale = w / width;
    picture->channels = req_ch;
    picture->rgba.assign(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * req_ch);
    stbi_image_free(pixels);
    return picture;
}

/* Writes a picture into the dump's folder of its twin's path, with its line in the folder's index,
 * unless the folder has the picture already. */
void dump_picture(const std::filesystem::path &root, const ZrTwinImage &twin, int width, int height,
                  const uint8_t *rgba) {
    char name[ZR_TWIN_IMAGE_NAME_CHARS];
    zr_twin_image_name(twin.index, name);
    const std::filesystem::path folder = root / twin_folder(twin.path);
    const std::filesystem::path file = folder / name;
    std::error_code ec;
    if (std::filesystem::exists(file, ec))
        return;
    std::filesystem::create_directories(folder, ec);
    if (zr_image_write_png(file.string().c_str(), width, height, rgba) != Z_OK) {
        zlog_write(log_channel(), ZLOG_WARN, "the image %s cannot be written", file.string().c_str());
        return;
    }
    if (std::FILE *index = std::fopen((folder / "index.txt").string().c_str(), "ab")) {
        std::fprintf(index, "%s %d x %d%s%s%s\n", name, width, height, twin.window ? " " : "",
                     twin.window ? twin.window : "",
                     zr_image_png_keeps_alpha(rgba, width, height) ? " alpha 0-255 as the console's, 128 opaque" : "");
        std::fclose(index);
    }
}

} // namespace

std::shared_ptr<Picture> pack_pbr_rmh(const Picture *roughness, const Picture *metallic, const Picture *orm,
                                      const Picture *height) {
    auto valid = [](const Picture *p) {
        if (!p || p->width <= 0 || p->height <= 0 || (p->channels != 1 && p->channels != 4))
            return false;
        return p->rgba.size() >=
               static_cast<size_t>(p->width) * static_cast<size_t>(p->height) * static_cast<size_t>(p->channels);
    };
    const Picture *r_src = valid(roughness) ? roughness : nullptr;
    const Picture *m_src = valid(metallic) ? metallic : nullptr;
    const Picture *orm_src = valid(orm) ? orm : nullptr;
    const Picture *h_src = valid(height) ? height : nullptr;

    const Picture *rough_map = r_src ? r_src : orm_src;
    const int rough_ch = (rough_map && rough_map->channels == 1) ? 0 : (r_src ? 0 : 1);
    const Picture *metal_map = m_src ? m_src : orm_src;
    const int metal_ch = (metal_map && metal_map->channels == 1) ? 0 : (m_src ? 0 : 2);

    uint8_t flags = ZR_PBR_RMH_NONE;
    if (rough_map)
        flags |= ZR_PBR_RMH_HAS_ROUGHNESS;
    if (metal_map)
        flags |= ZR_PBR_RMH_HAS_METALLIC;
    if (h_src)
        flags |= ZR_PBR_RMH_HAS_HEIGHT;
    if (flags == ZR_PBR_RMH_NONE)
        return nullptr;

    int dst_w = 0, dst_h = 0, dst_scale = 1;
    for (const Picture *src : {rough_map, metal_map, h_src}) {
        if (src && (src->width > dst_w || (src->width == dst_w && src->height > dst_h))) {
            dst_w = src->width;
            dst_h = src->height;
            dst_scale = src->scale > 0 ? src->scale : 1;
        }
    }
    if (dst_w <= 0 || dst_h <= 0)
        return nullptr;

    auto out = std::make_shared<Picture>();
    out->width = dst_w;
    out->height = dst_h;
    out->scale = dst_scale;
    out->rmh_flags = flags;
    out->rgba.resize(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 4);

    const bool same_size = (!rough_map || (rough_map->width == dst_w && rough_map->height == dst_h)) &&
                           (!metal_map || (metal_map->width == dst_w && metal_map->height == dst_h)) &&
                           (!h_src || (h_src->width == dst_w && h_src->height == dst_h));

    if (same_size) {
        const size_t count = static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h);
        uint8_t *dst = out->rgba.data();
        const uint8_t *rp = rough_map ? rough_map->rgba.data() : nullptr;
        const size_t rstep = rough_map ? static_cast<size_t>(rough_map->channels) : 0;
        const uint8_t *mp = metal_map ? metal_map->rgba.data() : nullptr;
        const size_t mstep = metal_map ? static_cast<size_t>(metal_map->channels) : 0;
        const uint8_t *hp = h_src ? h_src->rgba.data() : nullptr;
        const size_t hstep = h_src ? static_cast<size_t>(h_src->channels) : 0;
        for (size_t i = 0; i < count; i++) {
            const size_t off = i * 4;
            dst[off + 0] = rp ? rp[i * rstep + static_cast<size_t>(rough_ch)] : 255u;
            dst[off + 1] = mp ? mp[i * mstep + static_cast<size_t>(metal_ch)] : 0u;
            dst[off + 2] = hp ? hp[i * hstep] : 255u;
            dst[off + 3] = flags;
        }
    } else {
        auto sample_channel = [dst_w, dst_h](const Picture *src, int ch, int x, int y, uint8_t fallback) -> uint8_t {
            if (!src)
                return fallback;
            const int sx = src->width == dst_w ? x : static_cast<int>((static_cast<int64_t>(x) * src->width) / dst_w);
            const int sy =
                src->height == dst_h ? y : static_cast<int>((static_cast<int64_t>(y) * src->height) / dst_h);
            const size_t stride = static_cast<size_t>(src->channels);
            return src->rgba[(static_cast<size_t>(sy) * static_cast<size_t>(src->width) + static_cast<size_t>(sx)) *
                                 stride +
                             static_cast<size_t>(stride == 1 ? 0 : ch)];
        };
        uint8_t *dst = out->rgba.data();
        for (int y = 0; y < dst_h; y++) {
            for (int x = 0; x < dst_w; x++) {
                const size_t off = (static_cast<size_t>(y) * static_cast<size_t>(dst_w) + static_cast<size_t>(x)) * 4;
                dst[off + 0] = sample_channel(rough_map, rough_ch, x, y, 255u);
                dst[off + 1] = sample_channel(metal_map, metal_ch, x, y, 0u);
                dst[off + 2] = sample_channel(h_src, 0, x, y, 255u);
                dst[off + 3] = flags;
            }
        }
    }
    return out;
}

namespace {

/* Decodes a raw BC4 scalar map's level 0 to 1-channel R8 when it cannot take the BC5 fast path. */
std::shared_ptr<Picture> ensure_scalar_decoded(std::shared_ptr<Picture> p) {
    if (!p || p->gpu_format != ZR_GPU_FORMAT_BC4)
        return p;
    auto dec = std::make_shared<Picture>();
    dec->width = p->width;
    dec->height = p->height;
    dec->scale = p->scale;
    dec->channels = 1;
    dec->rgba.resize(static_cast<size_t>(p->width) * static_cast<size_t>(p->height));
    if (!zr_dds::decode_bc4_to_r8(p->width, p->height, p->compressed.data(), dec->rgba.data()))
        return nullptr;
    return dec;
}

/* Packs companion maps into the most compact GPU-native representation:
 * 1) BC5 (1 byte/px, zero decode, full pre-baked mips) when _r/_m are matching BC4 DDS without _h/_orm.
 * 2) RG8 (2 bytes/px) when _h is absent (rmh_flags carried via uniform bits).
 * 3) RGBA8 (4 bytes/px) when _h is present. */
std::shared_ptr<Picture> pack_pbr_rmh_compact(std::shared_ptr<Picture> roughness, std::shared_ptr<Picture> metallic,
                                              std::shared_ptr<Picture> orm, std::shared_ptr<Picture> height) {
    const bool r_bc4 = roughness && roughness->gpu_format == ZR_GPU_FORMAT_BC4 && !roughness->compressed.empty();
    const bool m_bc4 = metallic && metallic->gpu_format == ZR_GPU_FORMAT_BC4 && !metallic->compressed.empty();
    if (!height && !orm && (r_bc4 || m_bc4) && (!roughness || r_bc4) && (!metallic || m_bc4) &&
        (!roughness || !metallic || (roughness->width == metallic->width && roughness->height == metallic->height))) {
        const Picture *ref = roughness ? roughness.get() : metallic.get();
        const int levels = (roughness && metallic)
                               ? std::max(std::min(roughness->mip_levels, metallic->mip_levels), 1)
                               : std::max(ref->mip_levels, 1);
        size_t total_blocks = 0;
        for (int l = 0; l < levels; l++) {
            const size_t bx = (static_cast<size_t>(std::max(ref->width >> l, 1)) + 3u) / 4u;
            const size_t by = (static_cast<size_t>(std::max(ref->height >> l, 1)) + 3u) / 4u;
            total_blocks += bx * by;
        }
        const size_t need_bc4 = total_blocks * 8u;
        if ((!roughness || roughness->compressed.size() >= need_bc4) &&
            (!metallic || metallic->compressed.size() >= need_bc4)) {
            auto out = std::make_shared<Picture>();
            out->width = ref->width;
            out->height = ref->height;
            out->scale = ref->scale > 0 ? ref->scale : 1;
            out->gpu_format = ZR_GPU_FORMAT_BC5;
            out->mip_levels = levels;
            out->rmh_flags = static_cast<uint8_t>((roughness ? ZR_PBR_RMH_HAS_ROUGHNESS : 0u) |
                                                  (metallic ? ZR_PBR_RMH_HAS_METALLIC : 0u));
            out->compressed.resize(total_blocks * 16u);
            static const uint8_t kConst255[8] = {255, 255, 0, 0, 0, 0, 0, 0};
            static const uint8_t kConst0[8] = {0, 0, 0, 0, 0, 0, 0, 0};
            const uint8_t *rb = roughness ? roughness->compressed.data() : nullptr;
            const uint8_t *mb = metallic ? metallic->compressed.data() : nullptr;
            uint8_t *dst = out->compressed.data();
            for (size_t i = 0; i < total_blocks; i++) {
                std::memcpy(dst + i * 16u, rb ? rb + i * 8u : kConst255, 8);
                std::memcpy(dst + i * 16u + 8u, mb ? mb + i * 8u : kConst0, 8);
            }
            return out;
        }
    }

    roughness = ensure_scalar_decoded(std::move(roughness));
    metallic = ensure_scalar_decoded(std::move(metallic));
    height = ensure_scalar_decoded(std::move(height));

    if (height)
        return pack_pbr_rmh(roughness.get(), metallic.get(), orm.get(), height.get());

    auto valid = [](const Picture *p) {
        if (!p || p->width <= 0 || p->height <= 0 || (p->channels != 1 && p->channels != 4))
            return false;
        return p->rgba.size() >=
               static_cast<size_t>(p->width) * static_cast<size_t>(p->height) * static_cast<size_t>(p->channels);
    };
    const Picture *r_src = valid(roughness.get()) ? roughness.get() : nullptr;
    const Picture *m_src = valid(metallic.get()) ? metallic.get() : nullptr;
    const Picture *orm_src = valid(orm.get()) ? orm.get() : nullptr;
    const Picture *rough_map = r_src ? r_src : orm_src;
    const int rough_ch = (rough_map && rough_map->channels == 1) ? 0 : (r_src ? 0 : 1);
    const Picture *metal_map = m_src ? m_src : orm_src;
    const int metal_ch = (metal_map && metal_map->channels == 1) ? 0 : (m_src ? 0 : 2);
    uint8_t flags = ZR_PBR_RMH_NONE;
    if (rough_map)
        flags |= ZR_PBR_RMH_HAS_ROUGHNESS;
    if (metal_map)
        flags |= ZR_PBR_RMH_HAS_METALLIC;
    if (flags == ZR_PBR_RMH_NONE)
        return nullptr;

    int dst_w = 0, dst_h = 0, dst_scale = 1;
    for (const Picture *src : {rough_map, metal_map}) {
        if (src && (src->width > dst_w || (src->width == dst_w && src->height > dst_h))) {
            dst_w = src->width;
            dst_h = src->height;
            dst_scale = src->scale > 0 ? src->scale : 1;
        }
    }
    auto out = std::make_shared<Picture>();
    out->width = dst_w;
    out->height = dst_h;
    out->scale = dst_scale;
    out->gpu_format = ZR_GPU_FORMAT_RG8;
    out->channels = 2;
    out->rmh_flags = flags;
    out->rgba.resize(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 2u);

    const bool same_size = (!rough_map || (rough_map->width == dst_w && rough_map->height == dst_h)) &&
                           (!metal_map || (metal_map->width == dst_w && metal_map->height == dst_h));
    uint8_t *dst = out->rgba.data();
    if (same_size) {
        const size_t count = static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h);
        const uint8_t *rp = rough_map ? rough_map->rgba.data() : nullptr;
        const size_t rstep = rough_map ? static_cast<size_t>(rough_map->channels) : 0;
        const uint8_t *mp = metal_map ? metal_map->rgba.data() : nullptr;
        const size_t mstep = metal_map ? static_cast<size_t>(metal_map->channels) : 0;
        for (size_t i = 0; i < count; i++) {
            dst[i * 2u + 0] = rp ? rp[i * rstep + static_cast<size_t>(rough_ch)] : 255u;
            dst[i * 2u + 1] = mp ? mp[i * mstep + static_cast<size_t>(metal_ch)] : 0u;
        }
    } else {
        auto sample_ch = [dst_w, dst_h](const Picture *src, int ch, int x, int y, uint8_t fallback) -> uint8_t {
            if (!src)
                return fallback;
            const int sx = src->width == dst_w ? x : static_cast<int>((static_cast<int64_t>(x) * src->width) / dst_w);
            const int sy =
                src->height == dst_h ? y : static_cast<int>((static_cast<int64_t>(y) * src->height) / dst_h);
            const size_t stride = static_cast<size_t>(src->channels);
            return src->rgba[(static_cast<size_t>(sy) * static_cast<size_t>(src->width) + static_cast<size_t>(sx)) *
                                 stride +
                             static_cast<size_t>(stride == 1 ? 0 : ch)];
        };
        for (int y = 0; y < dst_h; y++) {
            for (int x = 0; x < dst_w; x++) {
                const size_t off = (static_cast<size_t>(y) * static_cast<size_t>(dst_w) + static_cast<size_t>(x)) * 2u;
                dst[off + 0] = sample_ch(rough_map, rough_ch, x, y, 255u);
                dst[off + 1] = sample_ch(metal_map, metal_ch, x, y, 0u);
            }
        }
    }
    return out;
}

} // namespace

std::shared_ptr<const Picture> find(State *s, int width, int height, const uint8_t *rgba, const ZrTwinImage *twin) {
    if (!active(s) || width <= 0 || height <= 0 || !rgba)
        return nullptr;
    if (!twin || !twin->path || !*twin->path || twin->index < 0) {
        std::lock_guard<std::mutex> lock(s->mutex);
        if (!s->unnamed_told)
            zlog_write(log_channel(), ZLOG_INFO,
                       "an image of %d x %d (%s) comes from a twin whose game path is not known: such images are "
                       "neither replaced nor dumped",
                       width, height, twin && twin->window ? twin->window : "");
        s->unnamed_told = true;
        return nullptr;
    }
    const std::string name = picture_key(*twin);
    std::filesystem::path dump_root;
    bool do_dump = false;
    ZfsSystem *files = nullptr;
    bool has_png = false, has_dds = false;
    bool try_base = false;
    bool want_pbr = false;
    bool has_n_png = false, has_n_dds = false;
    bool has_r_png = false, has_r_dds = false;
    bool has_m_png = false, has_m_dds = false;
    bool has_orm_png = false, has_orm_dds = false;
    bool has_h_png = false, has_h_dds = false;
    bool skip_n = false, skip_r = false, skip_m = false, skip_orm = false, skip_h = false;
    const std::string stem = picture_stem(name);
    {
        std::unique_lock<std::mutex> lock(s->mutex);
        if (!s->dump.empty() && s->dumped.insert(name).second) {
            dump_root = s->dump;
            do_dump = true;
        }
        if (!s->lookups || s->none.count(name)) {
            if (!do_dump)
                return nullptr;
        } else {
            auto at = s->found.find(name);
            if (at != s->found.end())
                if (std::shared_ptr<const Picture> kept = at->second.lock()) {
                    if (!do_dump)
                        return kept;
                    lock.unlock();
                    dump_picture(dump_root, *twin, width, height, rgba);
                    return kept;
                }
            files = s->files;
            has_png = s->has_png;
            has_dds = s->has_dds;
            try_base = !s->base_none.count(name);
            want_pbr = has_pbr_maps(s);
            if (want_pbr) {
                has_n_png = s->has_n_png;
                has_n_dds = s->has_n_dds;
                has_r_png = s->has_r_png;
                has_r_dds = s->has_r_dds;
                has_m_png = s->has_m_png;
                has_m_dds = s->has_m_dds;
                has_orm_png = s->has_orm_png;
                has_orm_dds = s->has_orm_dds;
                has_h_png = s->has_h_png;
                has_h_dds = s->has_h_dds;
                skip_n = s->none.count(stem + "_n") != 0;
                skip_r = s->none.count(stem + "_r") != 0;
                skip_m = s->none.count(stem + "_m") != 0;
                skip_orm = s->none.count(stem + "_orm") != 0;
                skip_h = s->none.count(stem + "_h") != 0;
            }
        }
    }
    /* Perform disk I/O, PNG/DDS decode, and PBR packing unlocked so worker threads scale in parallel. */
    if (do_dump)
        dump_picture(dump_root, *twin, width, height, rgba);
    if (!files)
        return nullptr;

    std::shared_ptr<Picture> picture;
    if (try_base) {
        bool is_dds = false;
        const std::string resolved = resolve_key(files, stem, has_png, has_dds, &is_dds);
        if (!resolved.empty())
            picture = load_diffuse(files, resolved, is_dds, width, height, zr_image_png_keeps_alpha(rgba, width, height));
    }
    std::vector<std::string> missing_companions;
    if (want_pbr) {
        auto load_companion = [&](bool try_png, bool try_dds, bool skip, const char *suffix, bool is_normal,
                                  bool single_channel) -> std::shared_ptr<Picture> {
            if (skip || (!try_png && !try_dds))
                return nullptr;
            const std::string cstem = stem + suffix;
            bool is_dds = false;
            const std::string key = resolve_key(files, cstem, try_png, try_dds, &is_dds);
            if (key.empty()) {
                missing_companions.push_back(cstem);
                return nullptr;
            }
            std::shared_ptr<Picture> map =
                load_companion_file(files, key, is_dds, width, height, is_normal, single_channel);
            if (!map)
                missing_companions.push_back(cstem);
            return map;
        };
        std::shared_ptr<Picture> normal = load_companion(has_n_png, has_n_dds, skip_n, "_n", true, false);
        std::shared_ptr<Picture> roughness = load_companion(has_r_png, has_r_dds, skip_r, "_r", false, true);
        std::shared_ptr<Picture> metallic = load_companion(has_m_png, has_m_dds, skip_m, "_m", false, true);
        std::shared_ptr<Picture> orm =
            (!roughness || !metallic) ? load_companion(has_orm_png, has_orm_dds, skip_orm, "_orm", false, false)
                                      : nullptr;
        std::shared_ptr<Picture> height_map = load_companion(has_h_png, has_h_dds, skip_h, "_h", false, true);
        std::shared_ptr<Picture> pbr_rmh =
            pack_pbr_rmh_compact(std::move(roughness), std::move(metallic), std::move(orm), std::move(height_map));
        if (normal || pbr_rmh) {
            if (!picture)
                picture = std::make_shared<Picture>();
            picture->normal = std::move(normal);
            picture->pbr_rmh = std::move(pbr_rmh);
        }
    }

    std::lock_guard<std::mutex> lock(s->mutex);
    if (s->files != files)
        return picture;
    for (const std::string &cstem : missing_companions)
        s->none.insert(cstem);
    if (picture) {
        if (!picture->has_pixels())
            s->base_none.insert(name);
        auto at = s->found.find(name);
        if (at != s->found.end())
            if (std::shared_ptr<const Picture> kept = at->second.lock())
                return kept;
        s->found[name] = picture;
    } else {
        s->none.insert(name);
    }
    return picture;
}

std::filesystem::path twin_folder(const char *path) {
    /* The place of a picture in the layout of a mod folder, without the picture's name. */
    char place[2048];
    const std::string key = std::string(path ? path : "") + ZMOD_FORMS_SUFFIX "\\00.png";
    zmod_path_of_key(key.c_str(), ZMOD_KIND_TEXTURES, place, sizeof(place));
    std::string relative = place;
    const size_t slash = relative.rfind('/');
    relative = slash == std::string::npos ? std::string() : relative.substr(0, slash);
    for (char &ch : relative)
        if (ch == ':')
            ch = '/';
    return std::filesystem::path(relative);
}

} // namespace zr_replace

void zr_twin_image_name(int index, char name[ZR_TWIN_IMAGE_NAME_CHARS]) {
    std::snprintf(name, ZR_TWIN_IMAGE_NAME_CHARS, "%02d.png", index < 0 ? 0 : index);
}

bool zr_image_png_keeps_alpha(const void *rgba, int width, int height) {
    const uint8_t *p = static_cast<const uint8_t *>(rgba);
    const size_t count = p && width > 0 && height > 0 ? static_cast<size_t>(width) * height : 0;
    for (size_t i = 0; i < count; i++)
        if (p[i * 4 + 3] > 128)
            return true;
    return false;
}

uint8_t zr_image_alpha_from_png(uint8_t alpha, bool keeps) {
    if (keeps)
        return alpha;
    return static_cast<uint8_t>((alpha * 128 + 127) / 255);
}

uint8_t zr_image_alpha_to_png(uint8_t alpha, bool keeps) {
    if (keeps)
        return alpha;
    const int value = (alpha * 255 + 64) / 128;
    return static_cast<uint8_t>(value < 255 ? value : 255);
}

int zr_image_write_png(const char *path, int width, int height, const void *rgba) {
    if (!path || width <= 0 || height <= 0 || !rgba)
        return Z_ERROR_INVALID_ARGUMENT;
    std::vector<uint8_t> pixels(static_cast<const uint8_t *>(rgba),
                                static_cast<const uint8_t *>(rgba) + static_cast<size_t>(width) * height * 4);
    const bool keeps = zr_image_png_keeps_alpha(rgba, width, height);
    for (size_t i = 3; i < pixels.size(); i += 4)
        pixels[i] = zr_image_alpha_to_png(pixels[i], keeps);
    return stbi_write_png(path, width, height, 4, pixels.data(), width * 4) ? Z_OK : Z_ERROR_IO;
}

int zr_image_write_png_as_is(const char *path, int width, int height, const void *rgba) {
    if (!path || width <= 0 || height <= 0 || !rgba)
        return Z_ERROR_INVALID_ARGUMENT;
    return stbi_write_png(path, width, height, 4, rgba, width * 4) ? Z_OK : Z_ERROR_IO;
}

int zr_image_read_png(const void *png, size_t size, int *width, int *height, int *channels, bool *sixteen,
                      uint8_t **rgba) {
    if (!png || !width || !height || !rgba || size == 0 || size > 0x7FFFFFFFu)
        return Z_ERROR_INVALID_ARGUMENT;
    const stbi_uc *bytes = static_cast<const stbi_uc *>(png);
    const int length = static_cast<int>(size);
    int w = 0, h = 0, n = 0;
    if (!stbi_info_from_memory(bytes, length, &w, &h, &n))
        return Z_ERROR_FORMAT;
    if (channels)
        *channels = n;
    if (sixteen)
        *sixteen = stbi_is_16_bit_from_memory(bytes, length) != 0;
    *rgba = stbi_load_from_memory(bytes, length, &w, &h, &n, 4);
    if (!*rgba)
        return Z_ERROR_FORMAT;
    *width = w;
    *height = h;
    return Z_OK;
}

void zr_image_free_png(uint8_t *rgba) {
    stbi_image_free(rgba);
}

int zr_image_check_replacement(const void *data, size_t size, int width, int height, int *scale, char *why,
                               size_t why_size) {
    char text[160] = "";
    int w = 0, h = 0;
    if (!data || size == 0 || width <= 0 || height <= 0) {
        std::snprintf(text, sizeof(text), "it is not a PNG or DDS picture");
    } else if (zr_dds::is_dds(data, size)) {
        zr_dds::Info info;
        if (!zr_dds::parse(data, size, kMaxSide, &info, text, sizeof(text))) {
            if (!text[0])
                std::snprintf(text, sizeof(text), "it is not a DDS picture");
        } else if (!zr_dds::is_diffuse_format(info.format)) {
            std::snprintf(text, sizeof(text), "it is a single- or two-channel DDS format, not RGBA color");
        } else {
            w = info.width;
            h = info.height;
            if (w % width != 0 || h % height != 0 || w / width != h / height)
                std::snprintf(text, sizeof(text), "it is %d x %d, not %d x %d times one whole factor on both sides", w,
                              h, width, height);
        }
    } else {
        int channels = 0;
        const stbi_uc *bytes = static_cast<const stbi_uc *>(data);
        const int length = size < 0x7FFFFFFFu ? static_cast<int>(size) : 0;
        if (length == 0 || !stbi_info_from_memory(bytes, length, &w, &h, &channels))
            std::snprintf(text, sizeof(text), "it is not a PNG or DDS picture");
        else if (stbi_is_16_bit_from_memory(bytes, length))
            std::snprintf(text, sizeof(text), "it has 16 bits per channel, not 8");
        else if (channels != 4)
            std::snprintf(text, sizeof(text), "it has %d channels, not the 4 of RGBA", channels);
        else if (w % width != 0 || h % height != 0 || w / width != h / height)
            std::snprintf(text, sizeof(text), "it is %d x %d, not %d x %d times one whole factor on both sides", w, h,
                          width, height);
        else if (w > kMaxSide || h > kMaxSide)
            std::snprintf(text, sizeof(text), "it is %d x %d, more than %d on a side", w, h, kMaxSide);
    }
    if (text[0]) {
        if (why && why_size)
            std::snprintf(why, why_size, "%s", text);
        return Z_ERROR_FORMAT;
    }
    if (scale)
        *scale = w / width;
    return Z_OK;
}

int zr_image_check_companion(const void *data, size_t size, int width, int height, int *scale, char *why,
                             size_t why_size) {
    char text[160] = "";
    int w = 0, h = 0;
    if (!data || size == 0 || width <= 0 || height <= 0) {
        std::snprintf(text, sizeof(text), "it is not a PNG or DDS picture");
    } else if (zr_dds::is_dds(data, size)) {
        zr_dds::Info info;
        if (!zr_dds::parse(data, size, kMaxSide, &info, text, sizeof(text))) {
            if (!text[0])
                std::snprintf(text, sizeof(text), "it is not a DDS picture");
        } else {
            w = info.width;
            h = info.height;
            if (w <= 0 || h <= 0 || w % width != 0 || h % height != 0 || w / width != h / height)
                std::snprintf(text, sizeof(text), "it is %d x %d, not %d x %d times one whole factor on both sides", w,
                              h, width, height);
        }
    } else {
        int channels = 0;
        const stbi_uc *bytes = static_cast<const stbi_uc *>(data);
        const int length = size < 0x7FFFFFFFu ? static_cast<int>(size) : 0;
        if (length == 0 || !stbi_info_from_memory(bytes, length, &w, &h, &channels))
            std::snprintf(text, sizeof(text), "it is not a PNG or DDS picture");
        else if (stbi_is_16_bit_from_memory(bytes, length))
            std::snprintf(text, sizeof(text), "it has 16 bits per channel, not 8");
        else if (channels < 1 || channels > 4)
            std::snprintf(text, sizeof(text), "it has %d channels, expected 1 to 4", channels);
        else if (w <= 0 || h <= 0 || w % width != 0 || h % height != 0 || w / width != h / height)
            std::snprintf(text, sizeof(text), "it is %d x %d, not %d x %d times one whole factor on both sides", w, h,
                          width, height);
        else if (w > kMaxSide || h > kMaxSide)
            std::snprintf(text, sizeof(text), "it is %d x %d, more than %d on a side", w, h, kMaxSide);
    }
    if (text[0]) {
        if (why && why_size)
            std::snprintf(why, why_size, "%s", text);
        return Z_ERROR_FORMAT;
    }
    if (scale)
        *scale = w / width;
    return Z_OK;
}
