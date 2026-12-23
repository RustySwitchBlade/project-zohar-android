/* Image replacement (zr_image_update_twin, docs/base/texture-replacement.md): the pictures' names,
 * the alpha scales and the check for mods with pictures, then without a window a small atlas made from "twin" pixels
 * drawn with 2x and 4x replacements of the same picture at the original size and at 1080 lines, which must give the
 * picture of the image itself pixel for pixel, a 2x replacement with more detail whose detail shows
 * inside each texel and never across one, an image with levels replaced, replacements of the wrong
 * size or kind refused, the dump of a run and the export of a twin loaded back as replacements. The
 * first argument is the folder for the files, the second the backend: default or vulkan. */
#include "engine/zgc_texture_twin.h"
#include "zr_dds.h"
#include "zr_replace.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zmod.h"
#include "zohar/zr.h"
#include "zohar/zr_scene.h"
#include "ztest.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static ZrContext *ctx;
static std::string root;

const int kWidth = 32, kHeight = 8;
/* The game path the atlas's twin belongs to, and the mod's file of its image 0. */
const char kAtlasPath[] = "data\\test\\atlas.xtx";
const char kAtlasFile[] = "textures/data/test/atlas.xtx/00.png";

static uint32_t rgba(int r, int g, int b, int a) {
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) | (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

/* The atlas: each texel of its own color (red from the column, green from the row), blue 200. A
 * picture scale times larger repeats each texel scale x scale times; with detail the right half of
 * every block has blue 100. */
static std::vector<uint8_t> atlas_pixels(int scale = 1, bool detail = false) {
    const int w = kWidth * scale, h = kHeight * scale;
    std::vector<uint8_t> texels(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t *p = &texels[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = static_cast<uint8_t>(8 + x / scale * 7);
            p[1] = static_cast<uint8_t>(16 + y / scale * 29);
            p[2] = detail && x % scale >= scale / 2 ? 100 : 200;
            p[3] = 128;
        }
    return texels;
}

struct Picture {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
    const uint8_t *at(int x, int y) const { return &rgba[(static_cast<size_t>(y) * width + x) * 4]; }
};

static Picture read_frame() {
    Picture p;
    ZTEST_CHECK_EQ(zr_target_size(ctx, ZR_SOURCE_FRAME, 0, &p.width, &p.height), Z_OK);
    p.rgba.resize(static_cast<size_t>(p.width) * p.height * 4);
    ZTEST_CHECK_EQ(zr_target_read_from(ctx, ZR_SOURCE_FRAME, 0, 0, 0, p.width, p.height, p.rgba.data()), Z_OK);
    return p;
}

static void sprite(ZrFrame *f, int x0, int y0, int x1, int y1, float s0, float t0, float s1, float t1) {
    const uint32_t c = rgba(128, 128, 128, 128);
    Zr2dVertex corners[2] = {Zr2dVertex{x0, y0, 0, c, s0, t0, 1.0f, 255}, Zr2dVertex{x1, y1, 0, c, s1, t1, 1.0f, 255}};
    zr_2d_sprite(f, corners);
}

/* Pieces of the atlas one texel per picture pixel, one mirrored, one half a pixel off the pixels, and
 * the whole atlas enlarged five times. */
static Picture draw(ZrImage *image) {
    ZrFrame *f = zr_frame_begin(ctx);
    zr_clear(f, 1, 1, rgba(0, 0, 0, 0));
    ZrState state;
    zr_state_default(&state);
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = image;
    state.texture_alpha = 0;
    state.texture_function = ZR_TFX_DECAL;
    zr_2d_set_state(f, &state);
    sprite(f, 100 * 16, 50 * 16, 108 * 16, 56 * 16, 4 / 32.0f, 1 / 8.0f, 12 / 32.0f, 7 / 8.0f);
    sprite(f, 108 * 16, 50 * 16, 116 * 16, 56 * 16, 12 / 32.0f, 1 / 8.0f, 21 / 32.0f, 8 / 8.0f);
    sprite(f, 130 * 16, 50 * 16, 138 * 16, 56 * 16, 12 / 32.0f, 1 / 8.0f, 4 / 32.0f, 7 / 8.0f);
    sprite(f, 150 * 16 + 8, 50 * 16, 158 * 16 + 8, 56 * 16, 4 / 32.0f, 1 / 8.0f, 12 / 32.0f, 7 / 8.0f);
    sprite(f, 100 * 16, 100 * 16, (100 + 5 * kWidth) * 16, (100 + 5 * kHeight) * 16, 0, 0, 1, 1);
    zr_frame_submit(f);
    return read_frame();
}

/* The texel column and row a pixel shows, or false when it shows none of the atlas. */
static bool texel_of(const uint8_t *p, int *x, int *y) {
    if ((p[2] != 200 && p[2] != 100) || (p[0] - 8) % 7 != 0 || (p[1] - 16) % 29 != 0)
        return false;
    *x = (p[0] - 8) / 7;
    *y = (p[1] - 16) / 29;
    return true;
}

/* A mod folder that holds one picture as the replacement of the atlas's image 0. */
static std::string mod_with(const std::string &name, int width, int height, const std::vector<uint8_t> &pixels) {
    const fs::path folder = fs::path(root) / name;
    const fs::path file = folder / kAtlasFile;
    fs::create_directories(file.parent_path());
    ZTEST_CHECK_EQ(zr_image_write_png(file.string().c_str(), width, height, pixels.data()), Z_OK);
    return folder.string();
}

/* The atlas made as a twin's image with the replacements of folder (none for an empty name), its
 * files mounted by their keys in the layout of a mod folder (zmod.h) as a mod's are. */
static ZfsSystem *files;
static void use_mod(const std::string &folder) {
    zr_context_set_image_files(ctx, nullptr);
    if (files)
        zfs_destroy(files);
    files = zfs_create(1);
    if (!folder.empty()) {
        std::vector<std::string> keys, paths;
        for (const auto &entry : fs::recursive_directory_iterator(folder)) {
            char key[1024];
            const std::string place = entry.path().lexically_relative(folder).generic_string();
            if (entry.is_regular_file() && zmod_key_of_path(place.c_str(), key, sizeof(key)) != ZMOD_KIND_NONE) {
                keys.push_back(key);
                paths.push_back(entry.path().string());
            }
        }
        std::vector<const char *> k, p;
        for (size_t i = 0; i < keys.size(); i++) {
            k.push_back(keys[i].c_str());
            p.push_back(paths[i].c_str());
        }
        ZTEST_CHECK(!keys.empty());
        ZTEST_CHECK_EQ(zfs_mount_files(files, k.data(), p.data(), k.size(), ZFS_OVERRIDE_PRIORITY), Z_OK);
    }
    zr_context_set_image_files(ctx, files);
}

static Picture draw_twin(const std::vector<uint8_t> &pixels, const char *path = kAtlasPath) {
    ZrImage *image = zr_image_create(ctx, kWidth, kHeight);
    const ZrTwinImage twin = {path, 0, "test window"};
    zr_image_update_twin(image, pixels.data(), &twin);
    int w = 0, h = 0;
    zr_image_size(image, &w, &h);
    ZTEST_CHECK(w == kWidth && h == kHeight);
    Picture p = draw(image);
    zr_image_destroy(image);
    return p;
}

static void pure_functions() {
    /* Only a mount above the game's packs counts as a mod with pictures. */
    {
        const fs::path folder = fs::path(root) / "has_png";
        fs::create_directories(folder / "data" / "a.xtx.edit");
        std::ofstream(folder / "data" / "a.xtx.edit" / "00.PNG") << "x";
        ZfsSystem *probe = zfs_create(1);
        zfs_mount_folder(probe, folder.string().c_str(), 0, ZFS_FOLDER_SLASHES);
        ZTEST_CHECK(!zfs_has_extension(probe, ".png", ZFS_OVERRIDE_PRIORITY));
        zfs_mount_folder(probe, folder.string().c_str(), ZFS_OVERRIDE_PRIORITY, ZFS_FOLDER_SLASHES);
        ZTEST_CHECK(zfs_has_extension(probe, ".png", ZFS_OVERRIDE_PRIORITY));
        ZTEST_CHECK(!zfs_has_extension(probe, ".wav", ZFS_OVERRIDE_PRIORITY));
        zfs_destroy(probe);
    }
    /* Alpha: 128 opaque on the original's scale, 255 in a PNG; every original value comes back. */
    ZTEST_CHECK_EQ(zr_image_alpha_to_png(128, false), 255);
    ZTEST_CHECK_EQ(zr_image_alpha_from_png(255, false), 128);
    ZTEST_CHECK_EQ(zr_image_alpha_to_png(0, false), 0);
    ZTEST_CHECK_EQ(zr_image_alpha_from_png(0, false), 0);
    ZTEST_CHECK_EQ(zr_image_alpha_to_png(64, false), 128);
    int back = 0;
    for (int a = 0; a <= 128; a++)
        back += zr_image_alpha_from_png(zr_image_alpha_to_png(static_cast<uint8_t>(a), false), false) == a ? 1 : 0;
    ZTEST_CHECK_EQ(back, 129);
    /* A picture with an alpha above opaque keeps the original's values in its PNG, every one of them. */
    {
        const uint8_t beyond[8] = {1, 2, 3, 200, 4, 5, 6, 128};
        const uint8_t within[8] = {1, 2, 3, 128, 4, 5, 6, 0};
        ZTEST_CHECK(zr_image_png_keeps_alpha(beyond, 2, 1));
        ZTEST_CHECK(!zr_image_png_keeps_alpha(within, 2, 1));
        int kept = 0;
        for (int a = 0; a <= 255; a++)
            kept += zr_image_alpha_from_png(zr_image_alpha_to_png(static_cast<uint8_t>(a), true), true) == a ? 1 : 0;
        ZTEST_CHECK_EQ(kept, 256);
    }
}

/* Mounts all layout files in folder into a new ZfsSystem at ZFS_OVERRIDE_PRIORITY. */
static ZfsSystem *mount_mod_folder(const fs::path &folder) {
    ZfsSystem *fs_sys = zfs_create(1);
    if (!folder.empty() && fs::exists(folder)) {
        std::vector<std::string> keys, paths;
        for (const auto &entry : fs::recursive_directory_iterator(folder)) {
            char key[1024];
            const std::string place = entry.path().lexically_relative(folder).generic_string();
            if (entry.is_regular_file() && zmod_key_of_path(place.c_str(), key, sizeof(key)) != ZMOD_KIND_NONE) {
                keys.push_back(key);
                paths.push_back(entry.path().string());
            }
        }
        std::vector<const char *> k, p;
        for (size_t i = 0; i < keys.size(); i++) {
            k.push_back(keys[i].c_str());
            p.push_back(paths[i].c_str());
        }
        if (!keys.empty())
            ZTEST_CHECK_EQ(zfs_mount_files(fs_sys, k.data(), p.data(), k.size(), ZFS_OVERRIDE_PRIORITY), Z_OK);
    }
    return fs_sys;
}

static void write_png_channels(const fs::path &file, int w, int h, int channels, const std::vector<uint8_t> &data) {
    fs::create_directories(file.parent_path());
    ZTEST_CHECK(stbi_write_png(file.string().c_str(), w, h, channels, data.data(), w * channels) != 0);
}

static void pbr_companion_maps() {
    /* Direct pack_pbr_rmh helper behavior. */
    ZTEST_CHECK(!zr_replace::pack_pbr_rmh(nullptr, nullptr, nullptr, nullptr));

    {
        /* pack_pbr_rmh: separate maps vs ORM shorthand vs mixed scale. */
        zr_replace::Picture r_pic, m_pic, orm_pic, h_pic;
        r_pic.width = 4;
        r_pic.height = 2;
        r_pic.scale = 2;
        r_pic.rgba.assign(4 * 2 * 4, 0);
        for (size_t i = 0; i < 4 * 2; i++)
            r_pic.rgba[i * 4 + 0] = static_cast<uint8_t>(100 + i);

        m_pic.width = 2;
        m_pic.height = 1;
        m_pic.scale = 1;
        m_pic.rgba = {50, 50, 50, 255, 220, 220, 220, 255};

        orm_pic.width = 4;
        orm_pic.height = 2;
        orm_pic.scale = 2;
        orm_pic.rgba.assign(4 * 2 * 4, 0);
        for (size_t i = 0; i < 4 * 2; i++) {
            orm_pic.rgba[i * 4 + 0] = 250; /* O (ignored by RMH pack) */
            orm_pic.rgba[i * 4 + 1] = 175; /* G = roughness */
            orm_pic.rgba[i * 4 + 2] = 65;  /* B = metallic */
            orm_pic.rgba[i * 4 + 3] = 255;
        }

        h_pic.width = 4;
        h_pic.height = 2;
        h_pic.scale = 2;
        h_pic.rgba.assign(4 * 2 * 4, 0);
        for (size_t i = 0; i < 4 * 2; i++)
            h_pic.rgba[i * 4 + 0] = 90;

        /* Mixed-scale separate _r (2x) + _m (1x) + _h (2x). */
        auto packed = zr_replace::pack_pbr_rmh(&r_pic, &m_pic, nullptr, &h_pic);
        ZTEST_CHECK(packed != nullptr);
        ZTEST_CHECK_EQ(packed->width, 4);
        ZTEST_CHECK_EQ(packed->height, 2);
        ZTEST_CHECK_EQ(packed->scale, 2);
        const uint8_t all_flags =
            ZR_PBR_RMH_HAS_ROUGHNESS | ZR_PBR_RMH_HAS_METALLIC | ZR_PBR_RMH_HAS_HEIGHT;
        for (int y = 0; y < 2; y++)
            for (int x = 0; x < 4; x++) {
                const size_t idx = static_cast<size_t>(y) * 4 + static_cast<size_t>(x);
                const uint8_t *px = &packed->rgba[idx * 4];
                ZTEST_CHECK_EQ(px[0], static_cast<uint8_t>(100 + idx));
                ZTEST_CHECK_EQ(px[1], x < 2 ? 50 : 220);
                ZTEST_CHECK_EQ(px[2], 90);
                ZTEST_CHECK_EQ(px[3], all_flags);
            }

        /* ORM shorthand only: G -> R (roughness), B -> G (metallic), height default 255. */
        auto orm_only = zr_replace::pack_pbr_rmh(nullptr, nullptr, &orm_pic, nullptr);
        ZTEST_CHECK(orm_only != nullptr);
        ZTEST_CHECK_EQ(orm_only->rgba[0], 175);
        ZTEST_CHECK_EQ(orm_only->rgba[1], 65);
        ZTEST_CHECK_EQ(orm_only->rgba[2], 255);
        ZTEST_CHECK_EQ(orm_only->rgba[3],
                       static_cast<uint8_t>(ZR_PBR_RMH_HAS_ROUGHNESS | ZR_PBR_RMH_HAS_METALLIC));

        /* Separate roughness overrides ORM roughness while ORM still provides metallic. */
        auto r_plus_orm = zr_replace::pack_pbr_rmh(&r_pic, nullptr, &orm_pic, nullptr);
        ZTEST_CHECK(r_plus_orm != nullptr);
        ZTEST_CHECK_EQ(r_plus_orm->rgba[0], 100);
        ZTEST_CHECK_EQ(r_plus_orm->rgba[1], 65);
        ZTEST_CHECK_EQ(r_plus_orm->rgba[3],
                       static_cast<uint8_t>(ZR_PBR_RMH_HAS_ROUGHNESS | ZR_PBR_RMH_HAS_METALLIC));

        /* Height only. */
        auto h_only = zr_replace::pack_pbr_rmh(nullptr, nullptr, nullptr, &h_pic);
        ZTEST_CHECK(h_only != nullptr);
        ZTEST_CHECK_EQ(h_only->rgba[0], 255);
        ZTEST_CHECK_EQ(h_only->rgba[1], 0);
        ZTEST_CHECK_EQ(h_only->rgba[2], 90);
        ZTEST_CHECK_EQ(h_only->rgba[3], static_cast<uint8_t>(ZR_PBR_RMH_HAS_HEIGHT));
    }

    const std::vector<uint8_t> orig = atlas_pixels(1); /* alpha == 128 -> keeps == false */
    const ZrTwinImage twin = {kAtlasPath, 0, "pbr test"};
    const fs::path base_rel = fs::path(kAtlasFile).parent_path();
    zr_replace::State *state = zr_replace::create();

    /* 1. Zero probe overhead / null maps when no mod mounts exist. */
    {
        ZfsSystem *empty_fs = zfs_create(1);
        zr_replace::set_files(state, empty_fs);
        ZTEST_CHECK(!zr_replace::active(state));
        ZTEST_CHECK(!zr_replace::has_pbr_maps(state));
        ZTEST_CHECK(!zr_replace::find(state, kWidth, kHeight, orig.data(), &twin));
        zr_replace::set_files(state, nullptr);
        zfs_destroy(empty_fs);
    }

    /* 2. Diffuse-only mod (no companion PNGs): has_pbr_maps is false and companion pointers are null. */
    {
        const fs::path folder = fs::path(root) / "pbr_diffuse_only";
        fs::remove_all(folder);
        const std::vector<uint8_t> diff2 = atlas_pixels(2);
        fs::create_directories(folder / base_rel);
        ZTEST_CHECK_EQ(zr_image_write_png((folder / kAtlasFile).string().c_str(), kWidth * 2, kHeight * 2, diff2.data()),
                       Z_OK);
        ZfsSystem *fs_sys = mount_mod_folder(folder);
        zr_replace::set_files(state, fs_sys);
        ZTEST_CHECK(zr_replace::active(state));
        ZTEST_CHECK(!zr_replace::has_pbr_maps(state));
        auto pic = zr_replace::find(state, kWidth, kHeight, orig.data(), &twin);
        ZTEST_CHECK(pic != nullptr);
        ZTEST_CHECK_EQ(pic->width, kWidth * 2);
        ZTEST_CHECK_EQ(pic->height, kHeight * 2);
        ZTEST_CHECK(!pic->normal);
        ZTEST_CHECK(!pic->pbr_rmh);
        zr_replace::set_files(state, nullptr);
        zfs_destroy(fs_sys);
    }

    /* 3. Full companion set: NN.png + NN_n.png (3-ch RGB) + NN_r.png (1-ch) + NN_m.png (1-ch) + NN_h.png (1-ch). */
    {
        const fs::path folder = fs::path(root) / "pbr_full";
        fs::remove_all(folder);
        const int w2 = kWidth * 2, h2 = kHeight * 2;
        const size_t n2 = static_cast<size_t>(w2) * static_cast<size_t>(h2);
        const std::vector<uint8_t> diff2 = atlas_pixels(2);
        fs::create_directories(folder / base_rel);
        ZTEST_CHECK_EQ(zr_image_write_png((folder / kAtlasFile).string().c_str(), w2, h2, diff2.data()), Z_OK);

        std::vector<uint8_t> normal_rgb(n2 * 3);
        for (size_t i = 0; i < n2; i++) {
            normal_rgb[i * 3 + 0] = 190;
            normal_rgb[i * 3 + 1] = 110;
            normal_rgb[i * 3 + 2] = 240;
        }
        write_png_channels(folder / base_rel / "00_n.png", w2, h2, 3, normal_rgb);
        write_png_channels(folder / base_rel / "00_r.png", w2, h2, 1, std::vector<uint8_t>(n2, 180));
        write_png_channels(folder / base_rel / "00_m.png", w2, h2, 1, std::vector<uint8_t>(n2, 240));
        write_png_channels(folder / base_rel / "00_h.png", w2, h2, 1, std::vector<uint8_t>(n2, 95));

        ZfsSystem *fs_sys = mount_mod_folder(folder);
        zr_replace::set_files(state, fs_sys);
        ZTEST_CHECK(zr_replace::has_pbr_maps(state));
        auto pic = zr_replace::find(state, kWidth, kHeight, orig.data(), &twin);
        ZTEST_CHECK(pic != nullptr);
        ZTEST_CHECK_EQ(pic->width, w2);
        ZTEST_CHECK_EQ(pic->height, h2);
        ZTEST_CHECK_EQ(pic->scale, 2);
        /* Diffuse PNG underwent PS2 0..128 alpha remapping (255 -> 128). */
        ZTEST_CHECK_EQ(pic->rgba[3], 128);

        /* Normal map loaded as linear RGBA8 with alpha 255 (NOT remapped to 128). */
        ZTEST_CHECK(pic->normal != nullptr);
        ZTEST_CHECK_EQ(pic->normal->width, w2);
        ZTEST_CHECK_EQ(pic->normal->height, h2);
        ZTEST_CHECK_EQ(pic->normal->scale, 2);
        ZTEST_CHECK_EQ(pic->normal->rgba[0], 190);
        ZTEST_CHECK_EQ(pic->normal->rgba[1], 110);
        ZTEST_CHECK_EQ(pic->normal->rgba[2], 240);
        ZTEST_CHECK_EQ(pic->normal->rgba[3], 255);

        /* Packed RMH map has R=roughness, G=metallic, B=height, A=0x07. */
        ZTEST_CHECK(pic->pbr_rmh != nullptr);
        ZTEST_CHECK_EQ(pic->pbr_rmh->width, w2);
        ZTEST_CHECK_EQ(pic->pbr_rmh->height, h2);
        ZTEST_CHECK_EQ(pic->pbr_rmh->scale, 2);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[0], 180);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[1], 240);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[2], 95);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[3],
                       static_cast<uint8_t>(ZR_PBR_RMH_HAS_ROUGHNESS | ZR_PBR_RMH_HAS_METALLIC |
                                            ZR_PBR_RMH_HAS_HEIGHT));

        /* Unreplaced twin index misses cleanly on first and repeated probes. */
        const ZrTwinImage missing_twin = {kAtlasPath, 1, "missing"};
        ZTEST_CHECK(!zr_replace::find(state, kWidth, kHeight, orig.data(), &missing_twin));
        ZTEST_CHECK(!zr_replace::find(state, kWidth, kHeight, orig.data(), &missing_twin));

        zr_replace::set_files(state, nullptr);
        zfs_destroy(fs_sys);
    }

    /* 4. NN_orm.png shorthand: G -> roughness, B -> metallic, flags = bit0 | bit1. */
    {
        const fs::path folder = fs::path(root) / "pbr_orm";
        fs::remove_all(folder);
        const int w2 = kWidth * 2, h2 = kHeight * 2;
        const size_t n2 = static_cast<size_t>(w2) * static_cast<size_t>(h2);
        const std::vector<uint8_t> diff2 = atlas_pixels(2);
        fs::create_directories(folder / base_rel);
        ZTEST_CHECK_EQ(zr_image_write_png((folder / kAtlasFile).string().c_str(), w2, h2, diff2.data()), Z_OK);

        std::vector<uint8_t> orm_rgb(n2 * 3);
        for (size_t i = 0; i < n2; i++) {
            orm_rgb[i * 3 + 0] = 210; /* occlusion */
            orm_rgb[i * 3 + 1] = 160; /* roughness (G) */
            orm_rgb[i * 3 + 2] = 45;  /* metallic (B) */
        }
        write_png_channels(folder / base_rel / "00_orm.png", w2, h2, 3, orm_rgb);

        ZfsSystem *fs_sys = mount_mod_folder(folder);
        zr_replace::set_files(state, fs_sys);
        ZTEST_CHECK(zr_replace::has_pbr_maps(state));
        auto pic = zr_replace::find(state, kWidth, kHeight, orig.data(), &twin);
        ZTEST_CHECK(pic != nullptr);
        ZTEST_CHECK(!pic->normal);
        ZTEST_CHECK(pic->pbr_rmh != nullptr);
        ZTEST_CHECK_EQ(pic->pbr_rmh->width, w2);
        ZTEST_CHECK_EQ(pic->pbr_rmh->height, h2);
        ZTEST_CHECK_EQ(pic->pbr_rmh->gpu_format, ZR_GPU_FORMAT_RG8);
        ZTEST_CHECK_EQ(pic->pbr_rmh->channels, 2);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[0], 160);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[1], 45);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rmh_flags,
                       static_cast<uint8_t>(ZR_PBR_RMH_HAS_ROUGHNESS | ZR_PBR_RMH_HAS_METALLIC));

        zr_replace::set_files(state, nullptr);
        zfs_destroy(fs_sys);
    }

    /* 5. Data maps do NOT undergo PS2 0..128 alpha remapping (4-ch RGBA normal map keeps exact alpha). */
    {
        const fs::path folder = fs::path(root) / "pbr_no_alpha_remap";
        fs::remove_all(folder);
        const int w1 = kWidth, h1 = kHeight;
        const size_t n1 = static_cast<size_t>(w1) * static_cast<size_t>(h1);
        std::vector<uint8_t> diff_rgba(n1 * 4, 255);
        write_png_channels(folder / kAtlasFile, w1, h1, 4, diff_rgba);

        std::vector<uint8_t> normal_rgba(n1 * 4, 0);
        const uint8_t test_alphas[4] = {255, 200, 64, 0};
        for (size_t i = 0; i < n1; i++) {
            normal_rgba[i * 4 + 0] = 128;
            normal_rgba[i * 4 + 1] = 128;
            normal_rgba[i * 4 + 2] = 255;
            normal_rgba[i * 4 + 3] = test_alphas[i % 4];
        }
        write_png_channels(folder / base_rel / "00_n.png", w1, h1, 4, normal_rgba);

        ZfsSystem *fs_sys = mount_mod_folder(folder);
        zr_replace::set_files(state, fs_sys);
        auto pic = zr_replace::find(state, kWidth, kHeight, orig.data(), &twin);
        ZTEST_CHECK(pic != nullptr);
        /* Diffuse alpha 255 IS remapped to 128 (because original has keeps == false). */
        ZTEST_CHECK_EQ(pic->rgba[3], 128);
        /* Companion normal map keeps exact raw alpha bytes untouched. */
        ZTEST_CHECK(pic->normal != nullptr);
        for (size_t i = 0; i < 4; i++)
            ZTEST_CHECK_EQ(pic->normal->rgba[i * 4 + 3], test_alphas[i]);

        zr_replace::set_files(state, nullptr);
        zfs_destroy(fs_sys);
    }

    /* 6. Companion-only mod (NO NN.png, only NN_n.png + NN_orm.png) over an original texture,
     *    plus refusal of invalid companion maps (wrong channel count / wrong aspect ratio). */
    {
        const fs::path folder = fs::path(root) / "pbr_companion_only";
        fs::remove_all(folder);
        const size_t n1 = static_cast<size_t>(kWidth) * static_cast<size_t>(kHeight);
        std::vector<uint8_t> flat_n(n1 * 3);
        for (size_t i = 0; i < n1; i++) {
            flat_n[i * 3 + 0] = 128;
            flat_n[i * 3 + 1] = 128;
            flat_n[i * 3 + 2] = 255;
        }
        write_png_channels(folder / base_rel / "00_n.png", kWidth, kHeight, 3, flat_n);
        std::vector<uint8_t> orm_rgb(n1 * 3);
        for (size_t i = 0; i < n1; i++) {
            orm_rgb[i * 3 + 0] = 255;
            orm_rgb[i * 3 + 1] = 120;
            orm_rgb[i * 3 + 2] = 20;
        }
        write_png_channels(folder / base_rel / "00_orm.png", kWidth, kHeight, 3, orm_rgb);
        /* 2-channel Grayscale+Alpha _r.png is accepted and overrides _orm roughness; wrong aspect ratio
         * _h.png (2x width, 3x height) must be refused cleanly without blocking _n, _r, or _orm. */
        write_png_channels(folder / base_rel / "00_r.png", kWidth, kHeight, 2, std::vector<uint8_t>(n1 * 2, 77));
        write_png_channels(folder / base_rel / "00_h.png", kWidth * 2, kHeight * 3, 1,
                           std::vector<uint8_t>(static_cast<size_t>(kWidth * 2) * static_cast<size_t>(kHeight * 3), 80));

        ZfsSystem *fs_sys = mount_mod_folder(folder);
        zr_replace::set_files(state, fs_sys);
        ZTEST_CHECK(zr_replace::has_pbr_maps(state));
        {
            auto pic = zr_replace::find(state, kWidth, kHeight, orig.data(), &twin);
            ZTEST_CHECK(pic != nullptr);
            ZTEST_CHECK(pic->rgba.empty());
            ZTEST_CHECK_EQ(pic->width, 0);
            ZTEST_CHECK_EQ(pic->height, 0);
            ZTEST_CHECK(pic->normal != nullptr);
            ZTEST_CHECK_EQ(pic->normal->width, kWidth);
            ZTEST_CHECK_EQ(pic->normal->height, kHeight);
            ZTEST_CHECK(pic->pbr_rmh != nullptr);
            ZTEST_CHECK_EQ(pic->pbr_rmh->gpu_format, ZR_GPU_FORMAT_RG8);
            ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[0], 77);
            ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[1], 20);
            /* Invalid _h.png was refused, so HAS_HEIGHT bit is clear. */
            ZTEST_CHECK_EQ(pic->pbr_rmh->rmh_flags,
                           static_cast<uint8_t>(ZR_PBR_RMH_HAS_ROUGHNESS | ZR_PBR_RMH_HAS_METALLIC));
        }
        /* After weak_ptr expiry, reloading companion-only entry still succeeds. */
        auto reloaded = zr_replace::find(state, kWidth, kHeight, orig.data(), &twin);
        ZTEST_CHECK(reloaded != nullptr);
        ZTEST_CHECK(reloaded->rgba.empty());
        ZTEST_CHECK(reloaded->normal != nullptr);
        ZTEST_CHECK(reloaded->pbr_rmh != nullptr);

        zr_replace::set_files(state, nullptr);
        zfs_destroy(fs_sys);
    }

    zr_replace::destroy(state);
}

/* ---- DDS test helpers & tests ---- */

static void put_u32(std::vector<uint8_t> &buf, size_t off, uint32_t v) {
    buf[off + 0] = static_cast<uint8_t>(v & 0xFFu);
    buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    buf[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    buf[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

static uint32_t fourcc(char a, char b, char c, char d) {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
}

static std::vector<uint8_t> make_dds_dx10(int w, int h, uint32_t dxgi_fmt, int mip_count,
                                          const std::vector<uint8_t> &payload, uint32_t dim = 3u,
                                          uint32_t misc = 0u, uint32_t array_size = 1u) {
    std::vector<uint8_t> out(4 + 124 + 20 + payload.size(), 0);
    put_u32(out, 0, fourcc('D', 'D', 'S', ' '));
    put_u32(out, 4 + 0, 124u);
    put_u32(out, 4 + 4, 0x1007u | (mip_count > 1 ? 0x20000u : 0u));
    put_u32(out, 4 + 8, static_cast<uint32_t>(h));
    put_u32(out, 4 + 12, static_cast<uint32_t>(w));
    put_u32(out, 4 + 24, static_cast<uint32_t>(mip_count));
    put_u32(out, 4 + 72, 32u);
    put_u32(out, 4 + 76, 0x4u); /* DDPF_FOURCC */
    put_u32(out, 4 + 80, fourcc('D', 'X', '1', '0'));
    put_u32(out, 4 + 104, 0x1000u);
    put_u32(out, 128 + 0, dxgi_fmt);
    put_u32(out, 128 + 4, dim);
    put_u32(out, 128 + 8, misc);
    put_u32(out, 128 + 12, array_size);
    if (!payload.empty())
        std::memcpy(out.data() + 148, payload.data(), payload.size());
    return out;
}

static std::vector<uint8_t> make_dds_fourcc(int w, int h, uint32_t fcc, int mip_count,
                                            const std::vector<uint8_t> &payload) {
    std::vector<uint8_t> out(4 + 124 + payload.size(), 0);
    put_u32(out, 0, fourcc('D', 'D', 'S', ' '));
    put_u32(out, 4 + 0, 124u);
    put_u32(out, 4 + 4, 0x1007u | (mip_count > 1 ? 0x20000u : 0u));
    put_u32(out, 4 + 8, static_cast<uint32_t>(h));
    put_u32(out, 4 + 12, static_cast<uint32_t>(w));
    put_u32(out, 4 + 24, static_cast<uint32_t>(mip_count));
    put_u32(out, 4 + 72, 32u);
    put_u32(out, 4 + 76, 0x4u); /* DDPF_FOURCC */
    put_u32(out, 4 + 80, fcc);
    put_u32(out, 4 + 104, 0x1000u);
    if (!payload.empty())
        std::memcpy(out.data() + 128, payload.data(), payload.size());
    return out;
}

static std::vector<uint8_t> make_dds_legacy_rgb(int w, int h, uint32_t pf_flags, uint32_t bits, uint32_t rm,
                                                uint32_t gm, uint32_t bm, uint32_t am,
                                                const std::vector<uint8_t> &payload) {
    std::vector<uint8_t> out(4 + 124 + payload.size(), 0);
    put_u32(out, 0, fourcc('D', 'D', 'S', ' '));
    put_u32(out, 4 + 0, 124u);
    put_u32(out, 4 + 4, 0x1007u);
    put_u32(out, 4 + 8, static_cast<uint32_t>(h));
    put_u32(out, 4 + 12, static_cast<uint32_t>(w));
    put_u32(out, 4 + 72, 32u);
    put_u32(out, 4 + 76, pf_flags);
    put_u32(out, 4 + 84, bits);
    put_u32(out, 4 + 88, rm);
    put_u32(out, 4 + 92, gm);
    put_u32(out, 4 + 96, bm);
    put_u32(out, 4 + 100, am);
    put_u32(out, 4 + 104, 0x1000u);
    if (!payload.empty())
        std::memcpy(out.data() + 128, payload.data(), payload.size());
    return out;
}

static void write_bytes(const fs::path &file, const std::vector<uint8_t> &bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    ZTEST_CHECK(out.good());
}

/* Encodes a solid-color 4x4 BC1 block (c0 > c1 -> opaque). */
static void make_bc1_solid(uint8_t r, uint8_t g, uint8_t b, uint8_t blk[8]) {
    const uint16_t c565 = static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    const uint16_t c0 = c565 > 0 ? c565 : 1u;
    const uint16_t c1 = 0u;
    blk[0] = static_cast<uint8_t>(c0 & 0xFFu);
    blk[1] = static_cast<uint8_t>(c0 >> 8);
    blk[2] = static_cast<uint8_t>(c1 & 0xFFu);
    blk[3] = static_cast<uint8_t>(c1 >> 8);
    blk[4] = blk[5] = blk[6] = blk[7] = 0u; /* all indices = 0 -> c0 */
}

/* Encodes a solid-value 4x4 BC4 block (exact value a). */
static void make_bc4_solid(uint8_t a, uint8_t blk[8]) {
    blk[0] = a;
    blk[1] = a;
    std::memset(blk + 2, 0, 6); /* all indices = 0 -> a */
}

/* Encodes a solid-RGBA 4x4 BC3 block (exact alpha a, RGB565 color). */
static void make_bc3_solid(uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint8_t blk[16]) {
    make_bc4_solid(a, blk);
    make_bc1_solid(r, g, b, blk + 8);
}

/* Encodes a solid-RG 4x4 BC5 block (exact r, g). */
static void make_bc5_solid(uint8_t r, uint8_t g, uint8_t blk[16]) {
    make_bc4_solid(r, blk);
    make_bc4_solid(g, blk + 8);
}

/* Encodes a solid-RGBA 4x4 BC7 mode-6 block (exact 8-bit R, G, B, A when LSBs match; even values exact). */
static void make_bc7_mode6_solid(uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint8_t blk[16]) {
    std::memset(blk, 0, 16);
    int bit = 0;
    auto put = [&](uint32_t v, int n) {
        for (int i = 0; i < n; i++, bit++)
            if ((v >> i) & 1u)
                blk[bit >> 3] |= static_cast<uint8_t>(1u << (bit & 7));
    };
    put(1u << 6, 7); /* mode 6 */
    const uint32_t r7 = r >> 1, g7 = g >> 1, b7 = b >> 1, a7 = a >> 1;
    put(r7, 7);
    put(r7, 7);
    put(g7, 7);
    put(g7, 7);
    put(b7, 7);
    put(b7, 7);
    put(a7, 7);
    put(a7, 7);
    const uint32_t p = r & 1u;
    put(p, 1);
    put(p, 1);
    /* Remaining 63 index bits are all 0 -> endpoint 0. */
}

/* Builds a deterministic non-trivial BC7 block in the requested mode (0..7) for CPU vs GPU tests. */
static void make_bc7_mode_block(int mode, uint8_t blk[16]) {
    std::memset(blk, 0, 16);
    blk[0] = static_cast<uint8_t>(1u << mode);
    for (int i = 1; i < 16; i++)
        blk[i] = static_cast<uint8_t>((mode * 37 + i * 73 + 19) & 0xFF);
}

static void dds_parser_and_decoders() {
    /* 1. Format validation & refusal cases. */
    {
        char why[160] = "";
        int scale = 0;
        /* Valid 2x BC7 DX10 DDS for kWidth x kHeight. */
        const int w2 = kWidth * 2, h2 = kHeight * 2;
        const size_t bc7_bytes = static_cast<size_t>((w2 / 4) * (h2 / 4) * 16);
        std::vector<uint8_t> bc7_data(bc7_bytes, 0);
        for (size_t b = 0; b < bc7_bytes; b += 16)
            make_bc7_mode6_solid(120, 200, 80, 254, bc7_data.data() + b);
        const auto dds_bc7 = make_dds_dx10(w2, h2, 98u, 1, bc7_data);
        ZTEST_CHECK_EQ(zr_image_check_replacement(dds_bc7.data(), dds_bc7.size(), kWidth, kHeight, &scale, why,
                                                  sizeof(why)),
                       Z_OK);
        ZTEST_CHECK_EQ(scale, 2);

        /* BC7_UNORM_SRGB (99) is also accepted for diffuse. */
        const auto dds_bc7_srgb = make_dds_dx10(w2, h2, 99u, 1, bc7_data);
        ZTEST_CHECK_EQ(zr_image_check_replacement(dds_bc7_srgb.data(), dds_bc7_srgb.size(), kWidth, kHeight, &scale,
                                                  why, sizeof(why)),
                       Z_OK);

        /* BC4 (80) and BC5 (83) and R8 (61) and RG8 (49) are REFUSED for diffuse, ACCEPTED for companion. */
        const size_t bc4_bytes = static_cast<size_t>((w2 / 4) * (h2 / 4) * 8);
        const auto dds_bc4 = make_dds_dx10(w2, h2, 80u, 1, std::vector<uint8_t>(bc4_bytes, 0));
        const auto dds_bc5 = make_dds_dx10(w2, h2, 83u, 1, std::vector<uint8_t>(bc7_bytes, 0));
        const auto dds_r8 = make_dds_dx10(w2, h2, 61u, 1, std::vector<uint8_t>(static_cast<size_t>(w2) * h2, 0));
        const auto dds_rg8 = make_dds_dx10(w2, h2, 49u, 1, std::vector<uint8_t>(static_cast<size_t>(w2) * h2 * 2, 0));
        for (const auto *bad_diff : {&dds_bc4, &dds_bc5, &dds_r8, &dds_rg8}) {
            ZTEST_CHECK_EQ(zr_image_check_replacement(bad_diff->data(), bad_diff->size(), kWidth, kHeight, nullptr,
                                                      why, sizeof(why)),
                           Z_ERROR_FORMAT);
            ZTEST_CHECK_EQ(zr_image_check_companion(bad_diff->data(), bad_diff->size(), kWidth, kHeight, &scale, why,
                                                    sizeof(why)),
                           Z_OK);
            ZTEST_CHECK_EQ(scale, 2);
        }

        /* Truncated payload is refused. */
        auto truncated = dds_bc7;
        truncated.resize(truncated.size() - 1);
        ZTEST_CHECK_EQ(zr_image_check_replacement(truncated.data(), truncated.size(), kWidth, kHeight, nullptr, why,
                                                  sizeof(why)),
                       Z_ERROR_FORMAT);

        /* Cubemap, texture array (0 or >1), 1D texture, BC6H float, premultiplied DXT2/DX10,
         * overflow mip count, 3D volume (with DDSD_DEPTH), wrong scale are refused. */
        const auto cubemap = make_dds_dx10(w2, h2, 98u, 1, bc7_data, 3u, 0x4u, 1u);
        const auto array0 = make_dds_dx10(w2, h2, 98u, 1, bc7_data, 3u, 0u, 0u);
        const auto array2 = make_dds_dx10(w2, h2, 98u, 1, bc7_data, 3u, 0u, 2u);
        const auto tex1d = make_dds_dx10(w2, h2, 98u, 1, bc7_data, 2u, 0u, 1u);
        const auto bc6h = make_dds_dx10(w2, h2, 95u, 1, bc7_data);
        const auto dxt2 = make_dds_fourcc(w2, h2, fourcc('D', 'X', 'T', '2'), 1, bc7_data);
        auto dx10_premul = make_dds_dx10(w2, h2, 98u, 1, bc7_data);
        put_u32(dx10_premul, 128 + 16, 2u); /* DDS_ALPHA_MODE_PREMULTIPLIED */
        auto bad_mips_ovf = dds_bc7;
        put_u32(bad_mips_ovf, 4 + 24, 0xFFFFFFFFu);
        auto vol_depth = dds_bc7;
        put_u32(vol_depth, 4 + 4, 0x801007u); /* DDSD_DEPTH */
        put_u32(vol_depth, 4 + 20, 4u);
        const auto bad_scale = make_dds_dx10(kWidth * 2, kHeight * 3, 98u, 1,
                                             std::vector<uint8_t>(static_cast<size_t>((kWidth * 2 / 4) *
                                                                                      (kHeight * 3 / 4) * 16),
                                                                  0));
        const std::vector<uint8_t> *const refused_list[] = {&cubemap,     &array0,       &array2,    &tex1d,
                                                            &bc6h,        &dxt2,         &dx10_premul,
                                                            &bad_mips_ovf, &vol_depth,   &bad_scale};
        for (const std::vector<uint8_t> *refused : refused_list) {
            ZTEST_CHECK_EQ(zr_image_check_replacement(refused->data(), refused->size(), kWidth, kHeight, nullptr, why,
                                                      sizeof(why)),
                           Z_ERROR_FORMAT);
            ZTEST_CHECK_EQ(zr_image_check_companion(refused->data(), refused->size(), kWidth, kHeight, nullptr, why,
                                                    sizeof(why)),
                           Z_ERROR_FORMAT);
        }

        /* Header resilience: dwDepth > 1 without DDSD_DEPTH is accepted as 2D; dwMipMapCount > 1
         * without DDSD_MIPMAPCOUNT still reads all mip levels; legacy 8-bit DDPF_RGB R8 works as companion. */
        auto stale_depth = dds_bc7;
        put_u32(stale_depth, 4 + 20, 4u); /* DDSD_DEPTH not set -> ignored */
        ZTEST_CHECK_EQ(zr_image_check_replacement(stale_depth.data(), stale_depth.size(), kWidth, kHeight, nullptr,
                                                  why, sizeof(why)),
                       Z_OK);

        std::vector<uint8_t> two_mip_bc7 = bc7_data;
        two_mip_bc7.resize(bc7_data.size() + static_cast<size_t>((kWidth / 4) * (kHeight / 4) * 16), 0);
        auto mips_no_flag = make_dds_dx10(w2, h2, 98u, 2, two_mip_bc7);
        put_u32(mips_no_flag, 4 + 4, 0x1007u); /* clear DDSD_MIPMAPCOUNT, keep dwMipMapCount = 2 */
        zr_dds::Info mip_info;
        ZTEST_CHECK(zr_dds::parse(mips_no_flag.data(), mips_no_flag.size(), 8192, &mip_info, why, sizeof(why)));
        ZTEST_CHECK_EQ(mip_info.mip_count, 2);

        const auto legacy_r8 = make_dds_legacy_rgb(w2, h2, 0x40u, 8u, 0xFFu, 0u, 0u, 0u,
                                                   std::vector<uint8_t>(static_cast<size_t>(w2) * h2, 144));
        ZTEST_CHECK_EQ(zr_image_check_companion(legacy_r8.data(), legacy_r8.size(), kWidth, kHeight, &scale, why,
                                                sizeof(why)),
                       Z_OK);
        ZTEST_CHECK_EQ(zr_image_check_replacement(legacy_r8.data(), legacy_r8.size(), kWidth, kHeight, nullptr, why,
                                                  sizeof(why)),
                       Z_ERROR_FORMAT);
    }

    /* 2. CPU block decoders: BC1, BC2, BC3, BC4, BC5 (with/without Z), BC7 mode 6, legacy BGRA8/RGB8/R8/L8A8. */
    {
        uint8_t rgba[64] = {};
        uint8_t bc1[8];
        make_bc1_solid(248, 128, 64, bc1);
        ZTEST_CHECK(zr_dds::decode_bc_to_rgba(ZR_GPU_FORMAT_BC1, 4, 4, bc1, false, rgba));
        ZTEST_CHECK_EQ(rgba[0], 255); /* 31 expanded to 8-bit */
        ZTEST_CHECK_EQ(rgba[1], 130); /* 32 expanded to 8-bit */
        ZTEST_CHECK_EQ(rgba[2], 66);  /* 8 expanded to 8-bit */
        ZTEST_CHECK_EQ(rgba[3], 255);

        uint8_t bc2[16] = {};
        std::memset(bc2, 0x77, 8); /* explicit 4-bit alpha 7 -> 0x77 (119) */
        make_bc1_solid(248, 0, 0, bc2 + 8);
        ZTEST_CHECK(zr_dds::decode_bc_to_rgba(ZR_GPU_FORMAT_BC2, 4, 4, bc2, false, rgba));
        ZTEST_CHECK_EQ(rgba[0], 255);
        ZTEST_CHECK_EQ(rgba[3], 0x77);

        uint8_t bc3[16];
        make_bc3_solid(248, 128, 64, 180, bc3);
        ZTEST_CHECK(zr_dds::decode_bc_to_rgba(ZR_GPU_FORMAT_BC3, 4, 4, bc3, false, rgba));
        ZTEST_CHECK_EQ(rgba[3], 180);

        uint8_t bc4[8];
        make_bc4_solid(213, bc4);
        ZTEST_CHECK(zr_dds::decode_bc_to_rgba(ZR_GPU_FORMAT_BC4, 4, 4, bc4, false, rgba));
        ZTEST_CHECK_EQ(rgba[0], 213);
        ZTEST_CHECK_EQ(rgba[1], 213);
        ZTEST_CHECK_EQ(rgba[2], 213);
        ZTEST_CHECK_EQ(rgba[3], 255);

        uint8_t bc5[16];
        make_bc5_solid(128, 128, bc5); /* flat tangent normal (0, 0) -> reconstructed Z = 255 */
        ZTEST_CHECK(zr_dds::decode_bc_to_rgba(ZR_GPU_FORMAT_BC5, 4, 4, bc5, true, rgba));
        ZTEST_CHECK_EQ(rgba[0], 128);
        ZTEST_CHECK_EQ(rgba[1], 128);
        ZTEST_CHECK_EQ(rgba[2], 255);
        ZTEST_CHECK_EQ(rgba[3], 255);
        ZTEST_CHECK(zr_dds::decode_bc_to_rgba(ZR_GPU_FORMAT_BC5, 4, 4, bc5, false, rgba));
        ZTEST_CHECK_EQ(rgba[2], 0);

        uint8_t bc7[16];
        make_bc7_mode6_solid(100, 150, 200, 250, bc7);
        ZTEST_CHECK(zr_dds::decode_bc_to_rgba(ZR_GPU_FORMAT_BC7, 4, 4, bc7, false, rgba));
        ZTEST_CHECK_EQ(rgba[0], 100);
        ZTEST_CHECK_EQ(rgba[1], 150);
        ZTEST_CHECK_EQ(rgba[2], 200);
        ZTEST_CHECK_EQ(rgba[3], 250);

        /* Legacy BGRA8 uncompressed DDS -> RGBA8 swizzle. */
        const std::vector<uint8_t> bgra = {10, 20, 30, 40};
        const auto dds_bgra = make_dds_legacy_rgb(1, 1, 0x41u, 32u, 0x00FF0000u, 0x0000FF00u, 0x000000FFu,
                                                  0xFF000000u, bgra);
        zr_dds::Info info;
        ZTEST_CHECK(zr_dds::parse(dds_bgra.data(), dds_bgra.size(), 8192, &info, nullptr, 0));
        ZTEST_CHECK(info.format == zr_dds::Format::BGRA8);
        ZTEST_CHECK(zr_dds::decode_level_rgba(info, dds_bgra.data() + info.data_offset, 0, false, rgba));
        ZTEST_CHECK_EQ(rgba[0], 30);
        ZTEST_CHECK_EQ(rgba[1], 20);
        ZTEST_CHECK_EQ(rgba[2], 10);
        ZTEST_CHECK_EQ(rgba[3], 40);
    }

    /* 3. zr_replace: DDS diffuse + DDS PBR companions + PNG/DDS priority resolution. */
    {
        const std::vector<uint8_t> orig = atlas_pixels(1); /* alpha == 128 -> keeps == false */
        const ZrTwinImage twin = {kAtlasPath, 0, "dds test"};
        const fs::path base_rel = fs::path(kAtlasFile).parent_path();
        zr_replace::State *state = zr_replace::create();

        /* Full DDS mod: 00.dds (BC7 2x) + 00_n.dds (BC5 2x) + 00_r.dds (BC4 2x) + 00_m.dds (R8 1x) + 00_h.dds (BC4 2x). */
        const fs::path folder = fs::path(root) / "dds_full_pbr";
        fs::remove_all(folder);
        const int w2 = kWidth * 2, h2 = kHeight * 2;
        const size_t nblk2 = static_cast<size_t>((w2 / 4) * (h2 / 4));
        std::vector<uint8_t> bc7(nblk2 * 16), bc5(nblk2 * 16), bc4_r(nblk2 * 8), bc4_h(nblk2 * 8);
        for (size_t i = 0; i < nblk2; i++) {
            make_bc7_mode6_solid(80, 140, 200, 254, bc7.data() + i * 16);
            make_bc5_solid(160, 110, bc5.data() + i * 16);
            make_bc4_solid(175, bc4_r.data() + i * 8);
            make_bc4_solid(90, bc4_h.data() + i * 8);
        }
        write_bytes(folder / base_rel / "00.dds", make_dds_dx10(w2, h2, 98u, 1, bc7));
        write_bytes(folder / base_rel / "00_n.dds", make_dds_fourcc(w2, h2, fourcc('A', 'T', 'I', '2'), 1, bc5));
        write_bytes(folder / base_rel / "00_r.dds", make_dds_fourcc(w2, h2, fourcc('A', 'T', 'I', '1'), 1, bc4_r));
        write_bytes(folder / base_rel / "00_m.dds",
                    make_dds_dx10(kWidth, kHeight, 61u, 1,
                                  std::vector<uint8_t>(static_cast<size_t>(kWidth) * kHeight, 230)));
        write_bytes(folder / base_rel / "00_h.dds", make_dds_dx10(w2, h2, 80u, 1, bc4_h));

        ZfsSystem *fs_sys = mount_mod_folder(folder);
        zr_replace::set_files(state, fs_sys);
        ZTEST_CHECK(zr_replace::active(state));
        ZTEST_CHECK(zr_replace::has_pbr_maps(state));
        auto pic = zr_replace::find(state, kWidth, kHeight, orig.data(), &twin);
        ZTEST_CHECK(pic != nullptr);
        ZTEST_CHECK_EQ(pic->width, w2);
        ZTEST_CHECK_EQ(pic->height, h2);
        ZTEST_CHECK_EQ(pic->scale, 2);
        ZTEST_CHECK_EQ(pic->gpu_format, ZR_GPU_FORMAT_BC7);
        ZTEST_CHECK(pic->alpha_norm);
        ZTEST_CHECK(pic->rgba.empty());
        ZTEST_CHECK_EQ(pic->compressed.size(), bc7.size());
        ZTEST_CHECK(pic->normal != nullptr);
        ZTEST_CHECK_EQ(pic->normal->gpu_format, ZR_GPU_FORMAT_BC5);
        ZTEST_CHECK_EQ(pic->normal->compressed.size(), bc5.size());
        ZTEST_CHECK(pic->pbr_rmh != nullptr);
        ZTEST_CHECK_EQ(pic->pbr_rmh->width, w2);
        ZTEST_CHECK_EQ(pic->pbr_rmh->height, h2);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[0], 175);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[1], 230);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[2], 90);
        ZTEST_CHECK_EQ(pic->pbr_rmh->rgba[3],
                       static_cast<uint8_t>(ZR_PBR_RMH_HAS_ROUGHNESS | ZR_PBR_RMH_HAS_METALLIC |
                                            ZR_PBR_RMH_HAS_HEIGHT));
        zr_replace::set_files(state, nullptr);
        zfs_destroy(fs_sys);

        /* BC4 _r.dds + BC4 _m.dds without _h.dds interleave directly into GPU-native BC5 (zero decode). */
        const fs::path bc5_rmh_folder = fs::path(root) / "dds_bc5_rmh";
        fs::remove_all(bc5_rmh_folder);
        std::vector<uint8_t> bc4_m(nblk2 * 8);
        for (size_t i = 0; i < nblk2; i++)
            make_bc4_solid(230, bc4_m.data() + i * 8);
        write_bytes(bc5_rmh_folder / base_rel / "00.dds", make_dds_dx10(w2, h2, 98u, 1, bc7));
        write_bytes(bc5_rmh_folder / base_rel / "00_r.dds", make_dds_dx10(w2, h2, 80u, 1, bc4_r));
        write_bytes(bc5_rmh_folder / base_rel / "00_m.dds", make_dds_dx10(w2, h2, 80u, 1, bc4_m));
        ZfsSystem *fs_bc5 = mount_mod_folder(bc5_rmh_folder);
        zr_replace::set_files(state, fs_bc5);
        auto pic_bc5 = zr_replace::find(state, kWidth, kHeight, orig.data(), &twin);
        ZTEST_CHECK(pic_bc5 != nullptr);
        ZTEST_CHECK(pic_bc5->pbr_rmh != nullptr);
        ZTEST_CHECK_EQ(pic_bc5->pbr_rmh->gpu_format, ZR_GPU_FORMAT_BC5);
        ZTEST_CHECK_EQ(pic_bc5->pbr_rmh->rmh_flags,
                       static_cast<uint8_t>(ZR_PBR_RMH_HAS_ROUGHNESS | ZR_PBR_RMH_HAS_METALLIC));
        ZTEST_CHECK(pic_bc5->pbr_rmh->rgba.empty());
        ZTEST_CHECK_EQ(pic_bc5->pbr_rmh->compressed.size(), bc4_r.size() * 2);
        std::vector<uint8_t> dec_rmh(static_cast<size_t>(w2) * h2 * 4);
        ZTEST_CHECK(zr_dds::decode_bc_to_rgba(ZR_GPU_FORMAT_BC5, w2, h2, pic_bc5->pbr_rmh->compressed.data(), false,
                                              dec_rmh.data()));
        ZTEST_CHECK_EQ(dec_rmh[0], 175);
        ZTEST_CHECK_EQ(dec_rmh[1], 230);
        zr_replace::set_files(state, nullptr);
        zfs_destroy(fs_bc5);

        /* Priority resolution: same mod has 00.png + 00.dds -> 00.dds wins; higher-priority mod's 00.png beats lower mod's 00.dds. */
        const fs::path mod_lo = fs::path(root) / "dds_prio_lo";
        const fs::path mod_hi = fs::path(root) / "dds_prio_hi";
        fs::remove_all(mod_lo);
        fs::remove_all(mod_hi);
        write_bytes(mod_lo / base_rel / "00.dds", make_dds_dx10(w2, h2, 98u, 1, bc7));
        write_png_channels(mod_lo / base_rel / "00.png", kWidth, kHeight, 4, atlas_pixels(1));
        write_png_channels(mod_hi / base_rel / "00.png", kWidth, kHeight, 4, atlas_pixels(1));

        /* Same mod: .dds wins over .png. */
        fs_sys = mount_mod_folder(mod_lo);
        zr_replace::set_files(state, fs_sys);
        auto same_mod_pic = zr_replace::find(state, kWidth, kHeight, orig.data(), &twin);
        ZTEST_CHECK(same_mod_pic != nullptr);
        ZTEST_CHECK_EQ(same_mod_pic->gpu_format, ZR_GPU_FORMAT_BC7);
        ZTEST_CHECK_EQ(same_mod_pic->scale, 2);
        zr_replace::set_files(state, nullptr);
        zfs_destroy(fs_sys);

        /* Two mods: higher-priority PNG beats lower-priority DDS. */
        fs_sys = zfs_create(1);
        const std::string k_dds = std::string(kAtlasPath) + ZMOD_FORMS_SUFFIX "\\00.dds";
        const std::string k_png = std::string(kAtlasPath) + ZMOD_FORMS_SUFFIX "\\00.png";
        const std::string p_dds = (mod_lo / base_rel / "00.dds").string();
        const std::string p_png = (mod_hi / base_rel / "00.png").string();
        const char *kd = k_dds.c_str(), *pd = p_dds.c_str();
        const char *kp = k_png.c_str(), *pp = p_png.c_str();
        ZTEST_CHECK_EQ(zfs_mount_files(fs_sys, &kd, &pd, 1, ZFS_OVERRIDE_PRIORITY), Z_OK);
        ZTEST_CHECK_EQ(zfs_mount_files(fs_sys, &kp, &pp, 1, ZFS_OVERRIDE_PRIORITY + 1), Z_OK);
        zr_replace::set_files(state, fs_sys);
        auto hi_png_pic = zr_replace::find(state, kWidth, kHeight, orig.data(), &twin);
        ZTEST_CHECK(hi_png_pic != nullptr);
        ZTEST_CHECK_EQ(hi_png_pic->gpu_format, ZR_GPU_FORMAT_RGBA8);
        ZTEST_CHECK_EQ(hi_png_pic->scale, 1);
        zr_replace::set_files(state, nullptr);
        zfs_destroy(fs_sys);

        zr_replace::destroy(state);
    }
}

/* GPU rendering tests for DDS replacements: BC1, BC3, BC7 (including all 8 modes vs CPU decoder),
 * full BC mip chains down to 1x1, single-mip BC mipmap generation fallback, uncompressed BGRA8 DDS,
 * alpha scaling (alpha_norm vs keeps > 128), and BC5 normal companion map. */
static void check_dds_gpu() {
    zr_context_set_resolution(ctx, 0, 0);
    const std::vector<uint8_t> pixels = atlas_pixels(1);
    const fs::path base_rel = fs::path(kAtlasFile).parent_path();
    const uint64_t errs_before = zr_gpu_error_count(zr_context_gpu(ctx));

    /* Helper: draw a single 1:1 sprite covering (0,0)-(kWidth,kHeight) with NORMAL blend over black
     * so both RGB and alpha scaling (128 opaque) are verified directly in the framebuffer. */
    auto draw_atlas_rect = [](ZrImage *image, bool blended) {
        ZrFrame *f = zr_frame_begin(ctx);
        zr_clear(f, 1, 1, rgba(0, 0, 0, 0));
        ZrState state;
        zr_state_default(&state);
        state.texture.kind = ZR_TEXTURE_IMAGE;
        state.texture.image = image;
        state.texture_alpha = blended ? 1 : 0;
        state.texture_function = ZR_TFX_DECAL;
        state.blend = blended ? ZR_BLEND_NORMAL : ZR_BLEND_NONE;
        zr_2d_set_state(f, &state);
        sprite(f, 0, 0, kWidth * 16, kHeight * 16, 0, 0, 1, 1);
        zr_frame_submit(f);
        return read_frame();
    };

    /* 1. BC7 2x replacement with full 7-level mip chain (64x16 -> 32x8 -> 16x4 -> 8x2 -> 4x1 -> 2x1 -> 1x1)
     *    + BC5 companion normal map (full mip chain), tested with both plain and multi-level image. */
    {
        const fs::path folder = fs::path(root) / "dds_gpu_bc7_mips";
        fs::remove_all(folder);
        const int w2 = kWidth * 2, h2 = kHeight * 2;
        const int mips = 7; /* 64x16 down to 1x1 */
        std::vector<uint8_t> bc7_chain, bc5_chain;
        for (int l = 0; l < mips; l++) {
            const int lw = std::max(w2 >> l, 1);
            const int lh = std::max(h2 >> l, 1);
            const size_t nblk = static_cast<size_t>(((lw + 3) / 4) * ((lh + 3) / 4));
            const size_t off = bc7_chain.size();
            bc7_chain.resize(off + nblk * 16);
            bc5_chain.resize(off + nblk * 16);
            for (size_t i = 0; i < nblk; i++) {
                make_bc7_mode6_solid(200, 100, 50, 128, bc7_chain.data() + off + i * 16);
                make_bc5_solid(128, 128, bc5_chain.data() + off + i * 16);
            }
        }
        write_bytes(folder / base_rel / "00.dds", make_dds_dx10(w2, h2, 98u, mips, bc7_chain));
        write_bytes(folder / base_rel / "00_n.dds", make_dds_dx10(w2, h2, 83u, mips, bc5_chain));
        use_mod(folder.string());

        ZrImage *img = zr_image_create(ctx, kWidth, kHeight);
        const ZrTwinImage twin = {kAtlasPath, 0, "bc7 mips"};
        zr_image_update_twin(img, pixels.data(), &twin);
        /* Opaque decal draw sees exact RGB (200, 100, 50). */
        const Picture decal = draw_atlas_rect(img, false);
        ZTEST_CHECK_EQ(decal.at(0, 0)[0], 200);
        ZTEST_CHECK_EQ(decal.at(0, 0)[1], 100);
        ZTEST_CHECK_EQ(decal.at(0, 0)[2], 50);
        /* Normal-blended draw over black: alpha 128/255 in DDS -> ~64/128 (0.5) on PS2 scale via alpha_norm! */
        const Picture blended = draw_atlas_rect(img, true);
        ZTEST_CHECK(std::abs(static_cast<int>(blended.at(0, 0)[0]) - 100) <= 2);
        ZTEST_CHECK(std::abs(static_cast<int>(blended.at(0, 0)[1]) - 50) <= 2);
        ZTEST_CHECK(std::abs(static_cast<int>(blended.at(0, 0)[2]) - 25) <= 2);
        /* zr_image_replaced_levels keeps the pre-authored mip chain without error. */
        ZTEST_CHECK(zr_image_replaced_levels(img, 0));
        const Picture after_levels = draw_atlas_rect(img, false);
        ZTEST_CHECK_EQ(after_levels.at(0, 0)[0], 200);
        zr_image_destroy(img);
    }

    /* 2. Single-mip BC3 (DXT5) DDS on a multi-level image (exercises CPU BC3 decode + mip generation). */
    {
        const fs::path folder = fs::path(root) / "dds_gpu_bc3_single";
        fs::remove_all(folder);
        const size_t nblk = static_cast<size_t>((kWidth / 4) * (kHeight / 4));
        std::vector<uint8_t> bc3(nblk * 16);
        for (size_t i = 0; i < nblk; i++)
            make_bc3_solid(248, 64, 128, 255, bc3.data() + i * 16);
        write_bytes(folder / base_rel / "00.dds", make_dds_fourcc(kWidth, kHeight, fourcc('D', 'X', 'T', '5'), 1, bc3));
        use_mod(folder.string());

        std::vector<uint8_t> chain(zr_texture_levels_bytes(kWidth, kHeight, zr_texture_levels_count(kWidth, kHeight)));
        zr_texture_levels_generate(pixels.data(), kWidth, kHeight, 0, chain.data());
        ZrImage *img = zr_image_create_levels(ctx, kWidth, kHeight, 3);
        const ZrTwinImage twin = {kAtlasPath, 0, "bc3 single"};
        zr_image_update_twin(img, chain.data(), &twin);
        const Picture p = draw_atlas_rect(img, false);
        ZTEST_CHECK_EQ(p.at(0, 0)[0], 255);
        ZTEST_CHECK_EQ(p.at(0, 0)[1], 65);
        ZTEST_CHECK_EQ(p.at(0, 0)[2], 132);
        zr_image_destroy(img);
    }

    /* 3. CPU BC7 decoder vs real WebGPU hardware BC7 decoder across ALL 8 BC7 modes (modes 0..7)
     *    for BOTH RGB AND ALPHA, including mode 4/5 rotations (0..3) and mode 4 idx_sel (0/1)! */
    {
        const fs::path folder = fs::path(root) / "dds_gpu_bc7_all_modes";
        fs::remove_all(folder);
        const int bx = kWidth / 4, by = kHeight / 4; /* 8 x 2 = 16 blocks */
        std::vector<uint8_t> blocks(static_cast<size_t>(bx * by) * 16);
        for (int i = 0; i < 8; i++)
            make_bc7_mode_block(i, blocks.data() + static_cast<size_t>(i) * 16);
        /* Second row: exercise mode 4 with rotations 1, 2, 3 and idx_sel = 1, plus mode 5 with rotations 1, 2, 3,
         * and mode 7 with non-trivial alpha. */
        for (int r = 0; r < 4; r++) {
            uint8_t *blk = blocks.data() + static_cast<size_t>(8 + r) * 16;
            make_bc7_mode_block(4, blk);
            /* Mode 4: bits 0..4 = 0x10, bits 5..6 = rotation, bit 7 = idx_sel. */
            blk[0] = static_cast<uint8_t>(0x10u | ((r & 3) << 5) | ((r & 1) << 7));
        }
        for (int r = 1; r <= 3; r++) {
            uint8_t *blk = blocks.data() + static_cast<size_t>(11 + r) * 16;
            make_bc7_mode_block(5, blk);
            /* Mode 5: bits 0..5 = 0x20, bits 6..7 = rotation. */
            blk[0] = static_cast<uint8_t>(0x20u | ((r & 3) << 6));
        }
        make_bc7_mode_block(7, blocks.data() + 15 * 16);
        blocks[15 * 16 + 1] ^= 0x5Au;

        std::vector<uint8_t> cpu_rgba(static_cast<size_t>(kWidth) * kHeight * 4);
        ZTEST_CHECK(zr_dds::decode_bc_to_rgba(ZR_GPU_FORMAT_BC7, kWidth, kHeight, blocks.data(), false,
                                              cpu_rgba.data()));
        write_bytes(folder / base_rel / "00.dds", make_dds_dx10(kWidth, kHeight, 98u, 1, blocks));
        use_mod(folder.string());

        ZrImage *img = zr_image_create(ctx, kWidth, kHeight);
        const ZrTwinImage twin = {kAtlasPath, 0, "bc7 modes"};
        zr_image_update_twin(img, pixels.data(), &twin);
        /* Draw with ZR_BLEND_NONE + texture_alpha=1 + ZR_TFX_DECAL: framebuffer RGBA stores exact
         * RGB and normalized alpha (texel.a * 128 / 128 = texel.a -> 0..255). */
        ZrFrame *f = zr_frame_begin(ctx);
        zr_clear(f, 1, 1, rgba(0, 0, 0, 0));
        ZrState st;
        zr_state_default(&st);
        st.texture.kind = ZR_TEXTURE_IMAGE;
        st.texture.image = img;
        st.texture_alpha = 1;
        st.texture_function = ZR_TFX_DECAL;
        st.blend = ZR_BLEND_NONE;
        st.color_mask = ZR_WRITE_ALL;
        zr_2d_set_state(f, &st);
        sprite(f, 0, 0, kWidth * 16, kHeight * 16, 0, 0, 1, 1);
        zr_frame_submit(f);
        const Picture gpu = read_frame();

        int max_diff = 0;
        for (int y = 0; y < kHeight; y++) {
            for (int x = 0; x < kWidth; x++) {
                const uint8_t *g = gpu.at(x, y);
                const uint8_t *c = &cpu_rgba[(static_cast<size_t>(y) * kWidth + x) * 4];
                for (int ch = 0; ch < 4; ch++)
                    max_diff = std::max(max_diff, std::abs(static_cast<int>(g[ch]) - static_cast<int>(c[ch])));
            }
        }
        if (max_diff > 1)
            std::fprintf(stderr, "  BC7 CPU vs GPU max RGBA diff = %d\n", max_diff);
        ZTEST_CHECK(max_diff <= 1);
        zr_image_destroy(img);
    }

    /* 4. Uncompressed BGRA8 DDS at 2x scale matches PNG replacement pixel-for-pixel. */
    {
        const fs::path folder = fs::path(root) / "dds_gpu_bgra8";
        fs::remove_all(folder);
        const int w2 = kWidth * 2, h2 = kHeight * 2;
        const std::vector<uint8_t> px2 = atlas_pixels(2);
        std::vector<uint8_t> bgra(px2.size());
        for (size_t i = 0; i < px2.size(); i += 4) {
            bgra[i + 0] = px2[i + 2];
            bgra[i + 1] = px2[i + 1];
            bgra[i + 2] = px2[i + 0];
            bgra[i + 3] = zr_image_alpha_to_png(px2[i + 3], false);
        }
        write_bytes(folder / base_rel / "00.dds", make_dds_dx10(w2, h2, 87u, 1, bgra));
        use_mod("");
        const Picture own = draw_twin(pixels);
        use_mod(folder.string());
        const Picture replaced = draw_twin(pixels);
        ZTEST_CHECK(replaced.rgba == own.rgba);
    }

    /* 5. PS2 overbright alpha (keeps == true, original has alpha > 128) with BC7 DDS:
     *    alpha_norm must be false so alpha=200 blends with factor 200/128 (~1.56x) under ZR_BLEND_ADD. */
    {
        const fs::path folder = fs::path(root) / "dds_gpu_keeps_alpha";
        fs::remove_all(folder);
        std::vector<uint8_t> overbright_orig = pixels;
        overbright_orig[3] = 200; /* triggers zr_image_png_keeps_alpha == true */
        const size_t nblk = static_cast<size_t>((kWidth / 4) * (kHeight / 4));
        std::vector<uint8_t> bc7(nblk * 16);
        for (size_t i = 0; i < nblk; i++)
            make_bc7_mode6_solid(100, 100, 100, 200, bc7.data() + i * 16);
        write_bytes(folder / base_rel / "00.dds", make_dds_dx10(kWidth, kHeight, 98u, 1, bc7));
        use_mod(folder.string());

        ZrImage *img = zr_image_create(ctx, kWidth, kHeight);
        const ZrTwinImage twin = {kAtlasPath, 0, "bc7 keeps"};
        zr_image_update_twin(img, overbright_orig.data(), &twin);
        ZrFrame *f = zr_frame_begin(ctx);
        zr_clear(f, 1, 1, rgba(0, 0, 0, 0));
        ZrState st;
        zr_state_default(&st);
        st.texture.kind = ZR_TEXTURE_IMAGE;
        st.texture.image = img;
        st.texture_alpha = 1;
        st.texture_function = ZR_TFX_DECAL;
        st.blend = ZR_BLEND_ADD; /* Cs * (As / 128) + Cd = 100 * 200 / 128 ~= 156 */
        zr_2d_set_state(f, &st);
        sprite(f, 0, 0, kWidth * 16, kHeight * 16, 0, 0, 1, 1);
        zr_frame_submit(f);
        const Picture p = read_frame();
        ZTEST_CHECK(std::abs(static_cast<int>(p.at(0, 0)[0]) - 156) <= 2);
        zr_image_destroy(img);
    }

    /* 6. Non-power-of-2 multiple-of-4 BC7 texture (12x12 -> 6x6 -> 3x3 -> 1x1) with full 4-level mip chain
     *    uploads and draws cleanly with zero WebGPU validation errors. */
    {
        const fs::path folder = fs::path(root) / "dds_gpu_npot_bc7";
        fs::remove_all(folder);
        const int nw = 12, nh = 12, mips = 4;
        std::vector<uint8_t> npot_orig(static_cast<size_t>(nw) * nh * 4, 128);
        std::vector<uint8_t> chain;
        for (int l = 0; l < mips; l++) {
            const int lw = std::max(nw >> l, 1);
            const int lh = std::max(nh >> l, 1);
            const size_t nblk = static_cast<size_t>(((lw + 3) / 4) * ((lh + 3) / 4));
            const size_t off = chain.size();
            chain.resize(off + nblk * 16);
            for (size_t i = 0; i < nblk; i++)
                make_bc7_mode6_solid(60, 180, 220, 254, chain.data() + off + i * 16);
        }
        write_bytes(folder / base_rel / "00.dds", make_dds_dx10(nw, nh, 98u, mips, chain));
        use_mod(folder.string());

        ZrImage *img = zr_image_create(ctx, nw, nh);
        const ZrTwinImage twin = {kAtlasPath, 0, "npot bc7"};
        zr_image_update_twin(img, npot_orig.data(), &twin);
        const Picture p = draw_atlas_rect(img, false);
        ZTEST_CHECK_EQ(p.at(0, 0)[0], 60);
        ZTEST_CHECK_EQ(p.at(0, 0)[1], 180);
        ZTEST_CHECK_EQ(p.at(0, 0)[2], 220);
        zr_image_destroy(img);
    }

    use_mod("");
    ZTEST_CHECK_EQ(zr_gpu_error_count(zr_context_gpu(ctx)), errs_before);
}

/* The checks at one size: lines 0 for the original. */
static void check_size(int lines) {
    int want_w = ZR_GAME_WIDTH, want_h = ZR_GAME_HEIGHT;
    if (lines > 0)
        zr_resolution_for_lines(lines, &want_w, &want_h);
    zr_context_set_resolution(ctx, lines > 0 ? want_w : 0, lines > 0 ? want_h : 0);
    std::printf("size %d x %d\n", want_w, want_h);
    const std::vector<uint8_t> pixels = atlas_pixels();

    use_mod("");
    const Picture own = draw_twin(pixels);
    int shown = 0;
    for (size_t i = 0; i < own.rgba.size(); i += 4)
        shown += own.rgba[i + 2] == 200 ? 1 : 0;
    ZTEST_CHECK(shown > 0);

    /* The same picture at 2 and 4 times the size draws every pixel as the image itself. */
    for (int scale : {2, 4}) {
        use_mod(mod_with("same" + std::to_string(scale), kWidth * scale, kHeight * scale, atlas_pixels(scale)));
        const Picture p = draw_twin(pixels);
        if (p.rgba != own.rgba)
            std::fprintf(stderr, "  the %dx replacement changed the picture\n", scale);
        ZTEST_CHECK(p.rgba == own.rgba);
    }

    /* More detail: each pixel still shows its own texel, the detail inside it. */
    use_mod(mod_with("detail", kWidth * 2, kHeight * 2, atlas_pixels(2, true)));
    const Picture detail = draw_twin(pixels);
    int wrong = 0, left = 0, right = 0;
    for (int y = 0; y < own.height; y++)
        for (int x = 0; x < own.width; x++) {
            int ox, oy, dx, dy;
            const bool a = texel_of(own.at(x, y), &ox, &oy), b = texel_of(detail.at(x, y), &dx, &dy);
            if (a != b || (a && (ox != dx || oy != dy))) {
                if (wrong++ < 4)
                    std::fprintf(stderr, "  target (%d,%d) shows another texel with the detailed replacement\n", x, y);
            } else if (b) {
                left += detail.at(x, y)[2] == 200 ? 1 : 0;
                right += detail.at(x, y)[2] == 100 ? 1 : 0;
            }
        }
    ZTEST_CHECK_EQ(wrong, 0);
    /* The enlarged atlas shows both halves of every texel. */
    ZTEST_CHECK(left > 0 && right > 0);
    /* An image of a twin without a path, or of another file, takes no replacement. */
    ZTEST_CHECK(draw_twin(pixels, nullptr).rgba == own.rgba);
    ZTEST_CHECK(draw_twin(pixels, "data\\test\\other.xtx").rgba == own.rgba);

    /* An image with levels of its own, replaced: levels are made from the replacement. */
    {
        use_mod(mod_with("levels", kWidth * 2, kHeight * 2, atlas_pixels(2)));
        std::vector<uint8_t> chain(zr_texture_levels_bytes(kWidth, kHeight, zr_texture_levels_count(kWidth, kHeight)));
        zr_texture_levels_generate(pixels.data(), kWidth, kHeight, 0, chain.data());
        ZrImage *image = zr_image_create_levels(ctx, kWidth, kHeight, 3);
        const ZrTwinImage twin = {kAtlasPath, 0, "test window"};
        zr_image_update_twin(image, chain.data(), &twin);
        const Picture p = draw(image);
        ZTEST_CHECK(p.rgba == own.rgba);
        zr_image_destroy(image);
    }

    /* Refused: not a whole factor, not the same factor both ways, not RGBA. The image keeps its own. */
    {
        use_mod(mod_with("odd", kWidth + 1, kHeight, atlas_pixels(1)));
        ZTEST_CHECK(draw_twin(pixels).rgba == own.rgba);
        std::vector<uint8_t> uneven(static_cast<size_t>(kWidth * 2) * kHeight * 3 * 4, 255);
        use_mod(mod_with("uneven", kWidth * 2, kHeight * 3, uneven));
        ZTEST_CHECK(draw_twin(pixels).rgba == own.rgba);
        const fs::path rgb = fs::path(root) / "rgb";
        fs::create_directories((rgb / kAtlasFile).parent_path());
        std::vector<uint8_t> three(static_cast<size_t>(kWidth * 2) * kHeight * 2 * 3, 255);
        ZTEST_CHECK(stbi_write_png((rgb / kAtlasFile).string().c_str(), kWidth * 2, kHeight * 2, 3, three.data(),
                                   kWidth * 2 * 3) != 0);
        use_mod(rgb.string());
        ZTEST_CHECK(draw_twin(pixels).rgba == own.rgba);
    }

    /* Companion-only mod (only 00_n.png, no 00.png): draws the original pixels unchanged. */
    {
        const fs::path folder = fs::path(root) / ("companion_only_gpu" + std::to_string(lines));
        fs::remove_all(folder);
        std::vector<uint8_t> flat_n(static_cast<size_t>(kWidth) * static_cast<size_t>(kHeight) * 3);
        for (size_t i = 0; i < static_cast<size_t>(kWidth) * static_cast<size_t>(kHeight); i++) {
            flat_n[i * 3 + 0] = 128;
            flat_n[i * 3 + 1] = 128;
            flat_n[i * 3 + 2] = 255;
        }
        write_png_channels(folder / fs::path(kAtlasFile).parent_path() / "00_n.png", kWidth, kHeight, 3, flat_n);
        use_mod(folder.string());
        ZTEST_CHECK(draw_twin(pixels).rgba == own.rgba);
    }

    /* The dump of a run, mounted as a mod, gives the image itself. */
    {
        const fs::path dump = fs::path(root) / ("dump" + std::to_string(lines));
        fs::remove_all(dump);
        use_mod("");
        zr_context_set_image_dump(ctx, dump.string().c_str());
        draw_twin(pixels);
        draw_twin(pixels);          /* once per picture */
        draw_twin(pixels, nullptr); /* not dumped without a path */
        zr_context_set_image_dump(ctx, nullptr);
        ZTEST_CHECK(fs::exists(dump / kAtlasFile));
        std::ifstream index((dump / kAtlasFile).parent_path() / "index.txt");
        std::stringstream text;
        text << index.rdbuf();
        ZTEST_CHECK(text.str() == "00.png 32 x 8 test window\n");
        int files_written = 0;
        for (const auto &entry : fs::recursive_directory_iterator(dump))
            files_written += entry.is_regular_file() ? 1 : 0;
        ZTEST_CHECK_EQ(files_written, 2);
        use_mod(dump.string());
        ZTEST_CHECK(draw_twin(pixels).rgba == own.rgba);
    }
    use_mod("");
}

/* A twin of one image (the layout of zgc_texture_twin.h), exported, gives the dump's file. */
static void export_twin() {
    const std::vector<uint8_t> pixels = atlas_pixels();
    std::vector<uint8_t> twin(32 + 48 + pixels.size(), 0);
    auto put32 = [&](size_t at, uint32_t v) {
        for (int i = 0; i < 4; i++)
            twin[at + i] = static_cast<uint8_t>(v >> (8 * i));
    };
    put32(0, zgc::kTextureTwinMagic);
    put32(4, zgc::kTextureTwinVersion);
    put32(24, static_cast<uint32_t>(twin.size()));
    put32(28, 1);
    twin[32] = kWidth;
    twin[34] = kHeight;
    put32(36, zgc::kTextureTwinFormatRgba);
    put32(48, 80);
    put32(64, 0x40);
    put32(76, zgc::kTextureTwinNoPalette);
    std::memcpy(twin.data() + 80, pixels.data(), pixels.size());
    const fs::path mod = fs::path(root) / "export";
    const fs::path folder = (mod / kAtlasFile).parent_path();
    fs::remove_all(mod);
    std::vector<zgc::ExportedTextureImage> images;
    std::string error;
    ZTEST_CHECK(zgc::export_texture_twin_images(twin.data(), twin.size(), folder.string(), images, error));
    ZTEST_CHECK_EQ(images.size(), 1u);
    if (images.size() == 1) {
        ZTEST_CHECK(images[0].name == "00.png");
        ZTEST_CHECK_EQ(images[0].window.base_block, 0x40u);
        ZTEST_CHECK(fs::exists(mod / kAtlasFile));
        std::ifstream index(folder / "index.txt");
        std::stringstream text;
        text << index.rdbuf();
        ZTEST_CHECK(text.str() == "00.png 32 x 8 base 0x40 width 0 format 0x00 x 0 y 0 palette 0xFFFFFFFF\n");
        const fs::path dump = fs::path(root) / "dump0" / kAtlasFile;
        if (fs::exists(dump))
            ZTEST_CHECK(fs::file_size(dump) == fs::file_size(mod / kAtlasFile));
    }
    /* The export mounted as a mod gives the image itself. */
    use_mod("");
    const Picture own = draw_twin(pixels);
    use_mod(mod.string());
    ZTEST_CHECK(draw_twin(pixels).rgba == own.rgba);
    use_mod("");
}

/* Padded cell sheets (zr_image_update_twin_padded, used by Episode III font sheets): replacements
 * and dumps use the unpadded cell layout (e.g. 640 x 768) while the GPU atlas pads every cell with
 * clamped edge borders (704 x 832). */
static void check_padded_sheet() {
    zr_context_set_resolution(ctx, 0, 0);
    const char *kFontPath = "mnu\\us\\font1.bin";
    const char *kFontFile = "textures/mnu/us/font1.bin/00.png";
    const int cols = 2, rows = 2, cell_w = 4, cell_h = 4, border = 1;
    const int src_w = cols * cell_w, src_h = rows * cell_h;                         /* 8 x 8 */
    const int dst_w = cols * (cell_w + 2 * border), dst_h = rows * (cell_h + 2 * border); /* 12 x 12 */

    auto make_cells = [&](int scale, const uint8_t colors[4][4]) {
        const int w = src_w * scale, h = src_h * scale;
        std::vector<uint8_t> out(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
        for (int r = 0; r < rows; r++) {
            for (int c = 0; c < cols; c++) {
                const uint8_t *col = colors[r * cols + c];
                for (int y = 0; y < cell_h * scale; y++) {
                    for (int x = 0; x < cell_w * scale; x++) {
                        uint8_t *p = &out[(static_cast<size_t>(r * cell_h * scale + y) * w +
                                           static_cast<size_t>(c * cell_w * scale + x)) *
                                          4u];
                        p[0] = col[0];
                        p[1] = col[1];
                        p[2] = col[2];
                        p[3] = col[3];
                    }
                }
            }
        }
        return out;
    };
    const uint8_t orig_colors[4][4] = {
        {200, 20, 20, 128}, {20, 200, 20, 128}, {20, 20, 200, 128}, {200, 200, 20, 128},
    };
    const uint8_t mod_colors[4][4] = {
        {20, 200, 220, 128}, {220, 20, 200, 128}, {220, 120, 20, 128}, {120, 220, 120, 128},
    };
    const std::vector<uint8_t> orig = make_cells(1, orig_colors);
    const ZrTwinImage twin = {kFontPath, 0, "font glyph sheet"};

    auto draw_cell0_linear = [&](ZrImage *image) {
        ZrFrame *frame = zr_frame_begin(ctx);
        zr_clear(frame, 1, 1, rgba(0, 0, 0, 0));
        ZrState state = {};
        zr_state_default(&state);
        state.texture.kind = ZR_TEXTURE_IMAGE;
        state.texture.image = image;
        state.texture_function = ZR_TFX_MODULATE;
        state.texture_alpha = 1;
        state.filter_linear = 1;
        state.clamp_u = 1;
        state.clamp_v = 1;
        zr_2d_set_state(frame, &state);
        /* Sample cell (0,0) across its full padded span [0, 6) in the 12x12 atlas: the border must
         * match cell 0's colour with zero bleed from neighbouring cells. */
        const float u0 = 0.5f / static_cast<float>(dst_w);
        const float v0 = 0.5f / static_cast<float>(dst_h);
        const float u1 = 5.5f / static_cast<float>(dst_w);
        const float v1 = 5.5f / static_cast<float>(dst_h);
        Zr2dVertex a = {0, 0, 0, 0x80808080u, u0, v0, 1.0f, 255};
        Zr2dVertex b = {64 * 16, 0, 0, 0x80808080u, u1, v0, 1.0f, 255};
        Zr2dVertex c = {0, 64 * 16, 0, 0x80808080u, u0, v1, 1.0f, 255};
        Zr2dVertex d = {64 * 16, 64 * 16, 0, 0x80808080u, u1, v1, 1.0f, 255};
        Zr2dVertex tris[6] = {a, b, c, c, b, d};
        zr_2d_triangles(frame, tris, 6);
        zr_frame_submit(frame);
        return read_frame();
    };

    /* Without a mod: pads original unpadded cells cleanly and keeps scale = 1. */
    use_mod("");
    {
        ZrImage *img = zr_image_create(ctx, dst_w, dst_h);
        zr_image_update_twin_padded(img, orig.data(), cols, rows, cell_w, cell_h, border, &twin);
        ZTEST_CHECK_EQ(zr_image_scale(img), 1);
        const Picture p = draw_cell0_linear(img);
        ZTEST_CHECK_EQ(p.at(32, 32)[0], 200);
        ZTEST_CHECK_EQ(p.at(32, 32)[1], 20);
        ZTEST_CHECK_EQ(p.at(32, 32)[2], 20);
        /* Near the right/bottom border of cell 0: clamped to cell 0, zero bleed from cell 1 (green). */
        ZTEST_CHECK_EQ(p.at(62, 62)[0], 200);
        ZTEST_CHECK_EQ(p.at(62, 62)[1], 20);
        ZTEST_CHECK_EQ(p.at(62, 62)[2], 20);
        zr_image_destroy(img);
    }

    /* With a 4x unpadded PNG replacement (32 x 32 for 8 x 8): accepted, padded to 48 x 48, scale = 4. */
    {
        const fs::path folder = fs::path(root) / "padded_4x";
        const fs::path file = folder / kFontFile;
        fs::remove_all(folder);
        fs::create_directories(file.parent_path());
        const std::vector<uint8_t> mod4 = make_cells(4, mod_colors);
        ZTEST_CHECK_EQ(zr_image_write_png(file.string().c_str(), src_w * 4, src_h * 4, mod4.data()), Z_OK);
        use_mod(folder.string());

        ZrImage *img = zr_image_create(ctx, dst_w, dst_h);
        zr_image_update_twin_padded(img, orig.data(), cols, rows, cell_w, cell_h, border, &twin);
        ZTEST_CHECK_EQ(zr_image_scale(img), 4);
        const Picture p = draw_cell0_linear(img);
        ZTEST_CHECK_EQ(p.at(32, 32)[0], 20);
        ZTEST_CHECK_EQ(p.at(32, 32)[1], 200);
        ZTEST_CHECK_EQ(p.at(32, 32)[2], 220);
        ZTEST_CHECK_EQ(p.at(62, 62)[0], 20);
        ZTEST_CHECK_EQ(p.at(62, 62)[1], 200);
        ZTEST_CHECK_EQ(p.at(62, 62)[2], 220);
        zr_image_destroy(img);
    }

    /* With a padded-sized PNG (12 x 12, not a multiple of 8 x 8): refused, keeps original pixels. */
    {
        const fs::path folder = fs::path(root) / "padded_wrong_size";
        const fs::path file = folder / kFontFile;
        fs::remove_all(folder);
        fs::create_directories(file.parent_path());
        std::vector<uint8_t> wrong(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 4u, 128);
        ZTEST_CHECK_EQ(zr_image_write_png(file.string().c_str(), dst_w, dst_h, wrong.data()), Z_OK);
        use_mod(folder.string());

        ZrImage *img = zr_image_create(ctx, dst_w, dst_h);
        zr_image_update_twin_padded(img, orig.data(), cols, rows, cell_w, cell_h, border, &twin);
        ZTEST_CHECK_EQ(zr_image_scale(img), 1);
        const Picture p = draw_cell0_linear(img);
        ZTEST_CHECK_EQ(p.at(32, 32)[0], 200);
        ZTEST_CHECK_EQ(p.at(32, 32)[1], 20);
        zr_image_destroy(img);
    }

    /* Dumping a padded sheet writes the unpadded dimensions (8 x 8), matching zmod extract/check. */
    {
        const fs::path dump = fs::path(root) / "padded_dump";
        fs::remove_all(dump);
        use_mod("");
        zr_context_set_image_dump(ctx, dump.string().c_str());
        ZrImage *img = zr_image_create(ctx, dst_w, dst_h);
        zr_image_update_twin_padded(img, orig.data(), cols, rows, cell_w, cell_h, border, &twin);
        zr_context_set_image_dump(ctx, nullptr);
        zr_image_destroy(img);

        const fs::path dumped = dump / kFontFile;
        ZTEST_CHECK(fs::exists(dumped));
        int dw = 0, dh = 0;
        std::ifstream in(dumped, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        uint8_t *rgba = nullptr;
        ZTEST_CHECK_EQ(zr_image_read_png(bytes.data(), bytes.size(), &dw, &dh, nullptr, nullptr, &rgba), Z_OK);
        ZTEST_CHECK_EQ(dw, src_w);
        ZTEST_CHECK_EQ(dh, src_h);
        zr_image_free_png(rgba);
    }

    /* Full Episode III font geometry (32 x 32 cells of 20 x 24, border 1 -> 640 x 768 unpadded,
     * 704 x 832 padded) with a 4x unpadded replacement (2560 x 3072 -> 2816 x 3328 padded). */
    {
        const char *kX3FontPath = "mnu\\us\\font1_full.bin";
        const char *kX3FontFile = "textures/mnu/us/font1_full.bin/00.png";
        const int x3_cols = 32, x3_rows = 32, x3_cw = 20, x3_ch = 24;
        const int x3_src_w = x3_cols * x3_cw, x3_src_h = x3_rows * x3_ch;
        const int x3_dst_w = x3_cols * (x3_cw + 2), x3_dst_h = x3_rows * (x3_ch + 2);
        const fs::path folder = fs::path(root) / "x3_font_4x";
        const fs::path file = folder / kX3FontFile;
        fs::remove_all(folder);
        fs::create_directories(file.parent_path());
        std::vector<uint8_t> x3_orig(static_cast<size_t>(x3_src_w) * static_cast<size_t>(x3_src_h) * 4u, 0);
        std::vector<uint8_t> x3_4x(static_cast<size_t>(x3_src_w * 4) * static_cast<size_t>(x3_src_h * 4) * 4u, 128);
        ZTEST_CHECK_EQ(zr_image_write_png(file.string().c_str(), x3_src_w * 4, x3_src_h * 4, x3_4x.data()), Z_OK);
        use_mod(folder.string());

        ZrImage *img = zr_image_create(ctx, x3_dst_w, x3_dst_h);
        const ZrTwinImage x3_twin = {kX3FontPath, 0, "font glyph sheet"};
        zr_image_update_twin_padded(img, x3_orig.data(), x3_cols, x3_rows, x3_cw, x3_ch, 1, &x3_twin);
        ZTEST_CHECK_EQ(zr_image_scale(img), 4);
        zr_image_destroy(img);
    }

    use_mod("");
}

static bool run_backend(const std::string &backend) {
    ZrContextDesc desc = {};
    desc.backend = backend == "vulkan" ? ZR_GPU_BACKEND_VULKAN : ZR_GPU_BACKEND_DEFAULT;
    desc.window_width = 1920;
    desc.window_height = 1080;
    ctx = zr_context_create(&desc);
    if (!ctx)
        return false;
    for (int lines : {0, 1080})
        check_size(lines);
    check_dds_gpu();
    check_padded_sheet();
    export_twin();
    zr_context_destroy(ctx);
    if (files)
        zfs_destroy(files);
    return true;
}

int main(int argc, char **argv) {
    zlog_add_console_sink();
    root = (fs::path(argc > 1 ? argv[1] : ".") / "image_replace").string();
    fs::remove_all(root);
    fs::create_directories(root);
    pure_functions();
    pbr_companion_maps();
    dds_parser_and_decoders();
    std::string backend = argc > 2 ? argv[2] : "default";
    if (!run_backend(backend)) {
        std::printf("no device for backend '%s', skipped\n", backend.c_str());
        return 77;
    }
    ZTEST_END();
}
