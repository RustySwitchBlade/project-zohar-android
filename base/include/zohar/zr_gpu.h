/* GPU device layer. Used only by the render services, the debug overlay and tools.
 *
 * The layer rasterises screen-space vertices. States are given under the
 * original hardware's own terms (blend equation selectors, alpha test, the
 * alpha mask bit) and mapped to pipeline states inside. Nothing here builds
 * or reads hardware packets.
 *
 * Calls record work. The work runs at zr_gpu_flush, zr_gpu_read or
 * zr_gpu_present. All calls are for the render thread. */
#ifndef ZOHAR_ZR_GPU_H
#define ZOHAR_ZR_GPU_H

#include "zohar/zbase.h"
#include "zohar/zp.h"

ZOHAR_EXTERN_C_BEGIN

typedef struct ZrGpuDevice ZrGpuDevice;
typedef struct ZrGpuTexture ZrGpuTexture;
typedef struct ZrGpuPipeline ZrGpuPipeline;

enum {
    ZR_GPU_BACKEND_DEFAULT = 0,
    ZR_GPU_BACKEND_VULKAN,
    ZR_GPU_BACKEND_METAL,
    ZR_GPU_BACKEND_DX12
};
enum {
    ZR_GPU_FORMAT_RGBA8 = 0,
    ZR_GPU_FORMAT_DEPTH24_STENCIL8 = 1,
    ZR_GPU_FORMAT_RG16F = 2,   /* two half floats */
    ZR_GPU_FORMAT_RGBA16F = 3, /* four half floats */
    ZR_GPU_FORMAT_RG32UI = 4,  /* two 32-bit unsigned integers */
    ZR_GPU_FORMAT_RGB10A2 = 5, /* three 10-bit and one 2-bit unsigned normalised */
    ZR_GPU_FORMAT_RG8 = 6,     /* two 8-bit unsigned normalised */
    ZR_GPU_FORMAT_R16UI = 7,   /* one 16-bit unsigned integer */
    ZR_GPU_FORMAT_BC7 = 8,     /* RGBA in 4x4 blocks of 16 bytes (zr_gpu_has_bc7); sides multiples of 4 */
    ZR_GPU_FORMAT_R8 = 9,      /* one 8-bit unsigned normalised */
    ZR_GPU_FORMAT_BC1 = 10,    /* RGBA (1-bit alpha) in 4x4 blocks of 8 bytes (zr_gpu_has_bc7); sides multiples of 4 */
    ZR_GPU_FORMAT_BC2 = 11,    /* RGBA (4-bit alpha) in 4x4 blocks of 16 bytes (zr_gpu_has_bc7); sides multiples of 4 */
    ZR_GPU_FORMAT_BC3 = 12,    /* RGBA (interpolated alpha) in 4x4 blocks of 16 bytes (zr_gpu_has_bc7); sides multiples of 4 */
    ZR_GPU_FORMAT_BC4 = 13,    /* R in 4x4 blocks of 8 bytes (zr_gpu_has_bc7); sides multiples of 4 */
    ZR_GPU_FORMAT_BC5 = 14     /* RG in 4x4 blocks of 16 bytes (zr_gpu_has_bc7); sides multiples of 4 */
};
/* Bytes of one pixel of a format. */
int zr_gpu_format_bytes(int format);

/* Extra outputs: per-pixel data that the draws of a pass write beside the picture, each in a
 * color attachment of its own. The output of kind k is the attachment 1 + k, whichever others the
 * pass has. A pass has them when zr_gpu_pass_begin_outputs gives them, and every pipeline drawn in
 * such a pass names the same set (ZrGpuPipelineDesc.outputs). */
enum {
    /* RG16F: where the pixel's surface was in the frame before less where it is now, in target
     * pixels. 0 for no motion and where nothing told where the surface was. */
    ZR_GPU_OUTPUT_MOTION = 0,
    /* RGB10A2: the surface's normal in the world mapped to 0..1 (n * 0.5 + 0.5) in xyz, a unit
     * vector facing out of the surface, and in the 2-bit w where it came from: 1 (3/3) the normals
     * of the surface's vertices, interpolated and brought to length 1, 2/3 the directions of a
     * normal table its vertices name, 1/3 the plane of the triangle itself (from the world
     * positions of the pixel's neighbours, facing the camera) where the vertices have none, 0 no
     * surface data. */
    ZR_GPU_OUTPUT_NORMAL = 1,
    /* RGBA8: the surface's color before light: the texel through the draw's texture function with
     * the vertices' color before light in place of their lit color, red, green and blue on the
     * scale of the picture, alpha 1 where a surface wrote it and 0 where none did. */
    ZR_GPU_OUTPUT_BASE_COLOR = 2,
    ZR_GPU_OUTPUT_ID = 3, /* RG32UI: a 64-bit identity of the surface's object, low word first, 0 for none */
    /* RG8: how much the surface mirrors the scene, in red: the share of its reflection strip that
     * the original added over it (ZrGpuDrawParams.reflect / 255), 0 for a surface without one; in
     * green its class and packed roughness: 0.05..0.50 painted scenery (0.50 - 0.45 * roughness,
     * 0.50 in classic), 0.55..1.00 lit character/object (1.00 - 0.45 * roughness, 1.00 in classic);
     * 0 in both where no surface wrote it. Drawn only for the screen-space reflections
     * (zr_reflect.h). */
    ZR_GPU_OUTPUT_REFLECT = 4,
    /* R16UI: packed contact-shadow receiver data (kind in bits 0..1, object class in bits 2..3,
     * shadow map caster owner in bits 4..15; 0 for non-receiver), written from ZrGpuDrawParams.contact. */
    ZR_GPU_OUTPUT_CONTACT = 5,
    ZR_GPU_OUTPUT_KINDS = 6
};
/* The ZR_GPU_FORMAT_ of an output kind. */
int zr_gpu_output_format(int kind);
/* What a draw that writes the extra outputs writes (ZrGpuPipelineDesc.output_source). */
enum {
    ZR_GPU_OUTPUT_ZERO = 0,  /* zero in every lane: a surface without such data */
    ZR_GPU_OUTPUT_VERTEX = 1 /* every output from the draw's ZrGpuSurface data and its texel */
};
enum {
    ZR_GPU_USAGE_SAMPLED = 1 << 0,
    ZR_GPU_USAGE_TARGET = 1 << 1,
    ZR_GPU_USAGE_COPY_SOURCE = 1 << 2,
    ZR_GPU_USAGE_COPY_DEST = 1 << 3,
    ZR_GPU_USAGE_STORAGE = 1 << 4
};

/* Blend selectors, with the original's meaning: color = (A - B) * C + D. */
enum { ZR_SEL_CS = 0, ZR_SEL_CD = 1, ZR_SEL_ZERO = 2 }; /* A, B and D */
/* C. ZR_SEL_ONE is not an original selector: it serves the forms that scale the source alone,
 * Cs * C + Cd and Cd - Cs * C, whose factor the draw applies to the source color in the fragment
 * stage (ZrGpuDrawParams.premultiply), above 1.0 too, and blends with one. The other forms with
 * ZR_SEL_AS or ZR_SEL_FIX draw the pixels whose factor is above 1.0 (alpha or FIX above 128) in
 * draws of their own, as the console's equation gives them (docs/base/render-device.md). */
enum { ZR_SEL_AS = 0, ZR_SEL_AD = 1, ZR_SEL_FIX = 2, ZR_SEL_ONE = 3 };
enum { ZR_PREMULTIPLY_NONE = 0, ZR_PREMULTIPLY_ALPHA = 1, ZR_PREMULTIPLY_FIX = 2 };
enum { ZR_DEPTH_ALWAYS = 0, ZR_DEPTH_GEQUAL = 1, ZR_DEPTH_GREATER = 2, ZR_DEPTH_NEVER = 3, ZR_DEPTH_EQUAL = 4 };
/* The mask bit: the top alpha bit of the original frame buffer, kept in the stencil buffer. */
enum { ZR_MASK_TEST_OFF = 0, ZR_MASK_TEST_SET = 1, ZR_MASK_TEST_CLEAR = 2 };
enum { ZR_MASK_WRITE_KEEP = 0, ZR_MASK_WRITE_SET = 1, ZR_MASK_WRITE_CLEAR = 2 };
enum { ZR_COLOR_MASK_RGB = 1, ZR_COLOR_MASK_ALPHA = 2 };
enum { ZR_TOPOLOGY_TRIANGLES = 0, ZR_TOPOLOGY_LINES = 1, ZR_TOPOLOGY_POINTS = 2 };

typedef struct ZrGpuPipelineDesc {
    uint8_t blend_enable;
    uint8_t blend_a, blend_b, blend_c, blend_d;
    uint8_t depth_test; /* ZR_DEPTH_ */
    uint8_t depth_write;
    uint8_t mask_test;  /* ZR_MASK_TEST_ */
    uint8_t mask_write; /* ZR_MASK_WRITE_ */
    uint8_t color_mask; /* ZR_COLOR_MASK_ bits */
    uint8_t topology;   /* ZR_TOPOLOGY_ */
    uint8_t has_depth;  /* the pass has a depth and mask attachment */
    /* The debug views of the picture (zr_views.h): 0 for the game's own drawing. A view replaces
     * the color the fragment stage computes, after its texture function and alpha test
     * (ZR_GPU_VIEW_), and polygon_lines draws the triangles' edges instead of their insides
     * (only where zr_gpu_polygon_lines says the device can). */
    uint8_t view;
    uint8_t polygon_lines;
    /* The extra outputs of the pass (bit k: kind k), those the draw writes (bit k: kind k; the
     * others keep what they hold) and what it writes to them (ZR_GPU_OUTPUT_ZERO or _VERTEX).
     * A draw with ZR_GPU_OUTPUT_VERTEX reads a ZrGpuSurface per vertex beside its vertices:
     * zr_gpu_vertex_surface, or zr_gpu_draw_indexed_from_surface. Not for the debug views. */
    uint8_t outputs;
    uint8_t output_write;
    uint8_t output_source;
    /* 1: the fragment stage lights each pixel (ZrGpuLighting): it reads a ZrGpuSurface per vertex
     * like a draw with ZR_GPU_OUTPUT_VERTEX, and the draw names its record in
     * ZrGpuDrawParams.lighting. Only where zr_gpu_lighting_supported says so. Not for the debug
     * views. */
    uint8_t lighting;
    /* 1: the draw has a second layer (ZrGpuDrawParams.second) that the fragment stage adds over the
     * first. Each vertex has a second-layer vertex beside it, whose texture coordinates, color and
     * fog the layer takes: zr_gpu_second_vertices, or the second_first of
     * zr_gpu_draw_indexed_from_surface. Not for the debug views. */
    uint8_t second;
    /* 1: noise of less than one level is added to the color the fragment stage gives, so that a
     * smooth gradient does not round into bands in the 8-bit target (video.dither). Not for the
     * debug views. */
    uint8_t dither;
    /* 1: the fragment stage reads the frame's ambient occlusion (zr_gpu_set_occlusion) and
     * multiplies the pixel's color before the blend by its factor at the pixel's depth, for
     * translucent scene draws after the occlusion passes. Not for the debug views. */
    uint8_t occlude;
    /* 1: vertex-only depth prepass pipeline with no fragment stage and no color targets, for a
     * pass opened with color = null and a depth_mask attachment. */
    uint8_t depth_only;
    /* Color attachment format: 0 for ZR_GPU_FORMAT_RGBA8, 1 for ZR_GPU_FORMAT_RGBA16F.
     * Normalized to 0 when depth_only is 1. */
    uint8_t color_format;
    /* 1: the fragment stage reads the pass's read-only depth texture (zr_gpu_set_soft_depth) and
     * softens intersections with opaque geometry, for blended non-depth-writing effects in a
     * depth-read-only pass. Not for the debug views or draws that write depth or extra outputs. */
    uint8_t soft_particle;
} ZrGpuPipelineDesc;

/* What a view pipeline writes. FLAT and TINT take their color from the fog color of the draw's
 * parameters, which the fragment stage of a view does not use for fog. */
enum {
    ZR_GPU_VIEW_NONE = 0,
    ZR_GPU_VIEW_FLAT = 1,         /* the given color, with the pixel's alpha */
    ZR_GPU_VIEW_TINT = 2,         /* the given color scaled by the brightness of the pixel's color */
    ZR_GPU_VIEW_COUNT = 3,        /* 1/255 in red: with an additive blend, a count of the pixel's draws */
    ZR_GPU_VIEW_TEXTURE_ONLY = 4, /* the vertex color taken as 128 (1.0) in red, green and blue */
    /* The pick pass (zr_views_pick): the given color exactly, alpha 1, so that a draw's number
     * written as a color reads back unchanged. The variants leave out the pixels where a blended
     * draw changes the picture by almost nothing: an alpha below 2 of 128 (a blend by the source
     * alpha), a color below 2 of 255 (an addition by a fixed share), or both multiplied (an
     * addition by the source alpha). */
    ZR_GPU_VIEW_ID = 5,
    ZR_GPU_VIEW_ID_ALPHA = 6,
    ZR_GPU_VIEW_ID_COLOR = 7,
    ZR_GPU_VIEW_ID_COLOR_ALPHA = 8,
    /* The level of detail each pixel's texture was sampled at (ZrGpuDrawParams.levels), as a ramp of
     * colors from blue at level 0 through cyan, green, yellow and red to magenta at level 5 and white
     * at 6, over the pixel's brightness; grey by brightness where the draw samples no levels. */
    ZR_GPU_VIEW_LEVELS = 9,
    ZR_GPU_VIEW_KINDS = 10
};

/* A screen-space vertex. x and y are pixels of the target in the original's
 * drawing coordinates (pixel centres on whole numbers). z is 0 to 16777215,
 * larger is nearer. q is the perspective term: texture coordinates are given
 * already divided (s/q, t/q) together with q. Use q = 1 for flat drawing. */
typedef struct ZrGpuVertex {
    float x, y, z, q;
    float u, v;         /* normalised texture coordinates */
    uint8_t r, g, b, a; /* original scale: 128 is 1.0 */
    float fog;          /* 0 = all fog color, 1 = none */
} ZrGpuVertex;

/* What the extra outputs know of a vertex beside its ZrGpuVertex: its x and y in the frame before,
 * in the same drawing coordinates, and its perspective term q there. q of 0 or less: the vertex
 * has no position of the frame before, and the pixels of its triangles get no motion. */
typedef struct ZrGpuMotion {
    float x, y, q;
} ZrGpuMotion;

/* Where a vertex's normal came from (ZrGpuSurface.normal[3]): the normal of its surface, the
 * nearest direction of a table the block names, or none. */
enum { ZR_GPU_NORMAL_NONE = 0, ZR_GPU_NORMAL_TABLE = 16384, ZR_GPU_NORMAL_VERTEX = 32767 };

/* What the extra outputs know of a vertex beside its ZrGpuVertex: its position in the frame
 * before, where it lies in the world, which way its surface faces there, its color before light
 * and the identity of its object. */
typedef struct ZrGpuSurface {
    ZrGpuMotion previous;
    float world[3];
    /* A unit vector in signed 16-bit fractions (32767 for 1), and the ZR_GPU_NORMAL_ it came from
     * in lane w. */
    int16_t normal[4];
    /* The color the texture function takes in place of the vertex's lit color for the base color
     * output, red, green and blue with 128 for 1.0 as the vertex colors. A draw lit per pixel
     * (ZrGpuPipelineDesc.lighting) takes the vertex color itself here, before the material color,
     * which its record holds. Lane w is not read. */
    uint8_t base_color[4];
    uint32_t id[2]; /* the identity of the vertex's object, low word first */
} ZrGpuSurface;

/* Texture functions and alpha tests, numbered as in the original. */
enum { ZR_TFX_MODULATE = 0, ZR_TFX_DECAL = 1, ZR_TFX_HIGHLIGHT = 2, ZR_TFX_HIGHLIGHT2 = 3 };
enum {
    ZR_ATEST_NEVER = 0,
    ZR_ATEST_ALWAYS = 1,
    ZR_ATEST_LESS = 2,
    ZR_ATEST_LEQUAL = 3,
    ZR_ATEST_EQUAL = 4,
    ZR_ATEST_GEQUAL = 5,
    ZR_ATEST_GREATER = 6,
    ZR_ATEST_NOTEQUAL = 7
};
enum { ZR_SAMPLER_LINEAR = 1 << 0, ZR_SAMPLER_CLAMP_U = 1 << 1, ZR_SAMPLER_CLAMP_V = 1 << 2 };
/* Second-layer blend mode (ZrGpuDrawParams.second.blend). */
enum {
    ZR_SECOND_BLEND_ADD = 0,    /* Cd + Cs * C (C from premultiply: alpha or FIX) */
    ZR_SECOND_BLEND_NORMAL = 1, /* (Cs - Cd) * As + Cd */
    ZR_SECOND_BLEND_FIXED = 2   /* (Cs - Cd) * FIX + Cd */
};

/* The level of detail of a texture with smaller levels (zr_gpu_texture_create_levels), chosen as the
 * original's rasteriser chose it: from the pixel's perspective term q, interpolated across the
 * triangle in screen space, never from the change of the texture coordinates between pixels, so that
 * the level does not depend on the size of the target. With q' = q times q_scale,
 *   level = k + log2(1 / q') * scale,
 * clamped to 0 to max_level, and for ZR_GPU_LEVELS_NEAREST rounded to the nearest whole level (a
 * half up) before the clamp; ZR_GPU_LEVELS_LINEAR blends the two levels around it. Above level 0
 * the texels of a level are taken nearest or linear by min_linear, at level 0 by the sampler's
 * ZR_SAMPLER_LINEAR. A draw whose texture has one level, or whose mode is ZR_GPU_LEVELS_NONE,
 * samples level 0 as without. zr_gpu_texture_level computes the same on the processor.
 *
 * ZR_GPU_LEVELS_CARD instead takes the level from the change of the texture coordinates between
 * pixels, as modern games do, but only where the texture is truly made smaller: with c the card's
 * level (log2 of the longer side of a pixel's footprint in texels of level 0), a pixel with c below
 * 1 (the texture drawn at more than half its size) samples level 0 exactly as a draw without levels
 * does, with no blend and no anisotropy; above, the level is min(c, 2 (c - 1)), from 0 at c = 1 to
 * the card's own from c = 2 on, blending between levels, with the bias of
 * zr_gpu_set_texture_level_bias and up to anisotropy samples along the direction a surface
 * recedes in (1 or 0: none). k, scale, q_scale and max_level are not read then. Anisotropy needs
 * linear filtering: a draw with ZR_SAMPLER_LINEAR off or min_linear 0 takes none. */
enum { ZR_GPU_LEVELS_NONE = 0, ZR_GPU_LEVELS_LINEAR = 1, ZR_GPU_LEVELS_NEAREST = 2, ZR_GPU_LEVELS_CARD = 3 };
typedef struct ZrGpuTextureLevels {
    float k;          /* the level at q' = 1 */
    float scale;      /* the factor of log2(1 / q'), 0 for the level k everywhere */
    float q_scale;    /* the factor on q (0 is taken as 1) */
    uint8_t mode;     /* ZR_GPU_LEVELS_ */
    uint8_t max_level;
    uint8_t min_linear;
    uint8_t anisotropy; /* ZR_GPU_LEVELS_CARD: 2, 4, 8 or 16 samples, else none */
} ZrGpuTextureLevels;
/* The bias added to the level the card chooses for the draws with ZR_GPU_LEVELS_CARD: where a way
 * of drawing that blends several pictures or samples (temporal anti-aliasing) wants sharper
 * textures, it gives a negative bias here. 0 by default. The original's levels are never biased. */
void zr_gpu_set_texture_level_bias(ZrGpuDevice *d, float bias);
/* The anisotropy step a draw with ZR_GPU_LEVELS_CARD takes for an anisotropy of 2, 4, 8 or 16 and its
 * sampler bits: 0 none (below 2, or a filter that is not linear), 1 to 4 for 2, 4, 8 and 16 samples. */
int zr_gpu_sampler_anisotropy(int anisotropy, int sampler);
/* The level of levels at the perspective term q (a fraction for ZR_GPU_LEVELS_LINEAR), 0 for
 * ZR_GPU_LEVELS_NONE. */
float zr_gpu_texture_level(const ZrGpuTextureLevels *levels, float q);

typedef struct ZrGpuDrawParams {
    uint8_t tfx;        /* ZR_TFX_, used when a texture is given */
    uint8_t tcc;        /* 1: the texture's alpha takes part */
    uint8_t alpha_test; /* ZR_ATEST_. Pixels that fail are discarded */
    uint8_t alpha_ref;
    uint8_t alpha_test_invert; /* discard the pixels that pass instead (second draw of a two-draw state) */
    uint8_t fog_enable;
    uint8_t fix; /* blend constant, 128 is 1.0 */
    uint8_t fog_r, fog_g, fog_b;
    uint8_t premultiply; /* ZR_PREMULTIPLY_: scale the source color by alpha / 128 or FIX / 128 */
    /* 1: the texture function and the premultiplication in whole levels rounded down (ZrState.integer_color) */
    uint8_t integer_color;
    /* When any weight is non-zero on a textured draw, sampled RGB becomes
     * min((R * w0 + G * w1 + B * w2) / 128, 255) on all three channels before the texture function. */
    uint8_t luma_weights[3];
    uint8_t scissor_enable;
    int scissor_x, scissor_y, scissor_w, scissor_h;
    /* The texture is a target, which stores alpha with 1.0 for the original's 128 (an image
     * stores the original's byte). Its alpha is brought to the original's scale. */
    uint8_t texture_is_target;
    /* For a draw from buffers of compute work, whose vertices the device does not see: 1 when
     * vertex_alpha_high holds the highest alpha byte of its vertices (else 255 is taken). The
     * device finds it itself for the vertices of its streams. It decides whether a blend by the
     * source alpha can have a factor above 1.0. */
    uint8_t vertex_alpha_known;
    uint8_t vertex_alpha_high;
    /* For a pipeline with ZrGpuPipelineDesc.lighting: n names the record n - 1 of those given with
     * zr_gpu_lighting since the last flush or present. */
    uint32_t lighting;
    /* For a pipeline with ZrGpuPipelineDesc.second: the second layer, blended over the first
     * layer's color as the target stores it:
     *   ZR_SECOND_BLEND_ADD:    Cd + Cs * C with C the alpha or FIX (ZR_PREMULTIPLY_ALPHA or _FIX)
     *   ZR_SECOND_BLEND_NORMAL: (Cs - Cd) * As + Cd
     *   ZR_SECOND_BLEND_FIXED:  (Cs - Cd) * FIX + Cd
     * clamped, which is what a second draw with no depth write gives on the pixels the first draw
     * wrote. The layer has its own texture (an image or none), fog color and lighting record. A
     * pixel whose layer fails its alpha test keeps the first layer's color. */
    struct {
        ZrGpuTexture *texture; /* the layer's texture, an image (null for none) */
        int sampler;           /* ZR_SAMPLER_ bits of the layer's texture */
        uint8_t tfx, tcc;
        uint8_t alpha_test, alpha_ref;
        uint8_t fog_enable;
        uint8_t fog_r, fog_g, fog_b;
        uint8_t fix;
        uint8_t premultiply;
        uint8_t integer_color;
        uint8_t write_alpha; /* 1: the layer's alpha replaces the first layer's */
        uint8_t blend;       /* ZR_SECOND_BLEND_ */
        uint32_t lighting;   /* the layer's lighting record as ZrGpuDrawParams.lighting names one, or 0 */
    } second;
    /* The level of detail of the texture where it has smaller levels. Zero: level 0. */
    ZrGpuTextureLevels levels;
    /* For a draw that writes ZR_GPU_OUTPUT_REFLECT from its vertices: the share of the surface's
     * reflection strip, 255 for all of it, which the output holds. 0 for a surface without one. */
    uint8_t reflect;
    /* For a draw that writes ZR_GPU_OUTPUT_CONTACT: packed 16-bit receiver word (kind | obj<<2 | owner<<4). */
    uint16_t contact;
    /* 1: allow HDR color values above 255.0 (1.0) in per-pixel lighting, modulation and additive
     * second strips when rendering into an RGBA16F target for tone mapping. */
    uint8_t hdr;
    /* Analytical fwidth edge anti-aliasing for alpha-tested normal-blended cutouts at raised
     * internal resolution: 0 off, 1 centered edge smoothing (non-depth-writing), 2 conservative
     * inner-edge smoothing (depth-writing, never admits pixels below the cutout threshold). */
    uint8_t alpha_aa;
    /* 1: enable physically-based material shading (GGX specular, roughness/metallic derivation,
     * character skin subsurface scattering, close-up micro-detail, and roughness-aware SSR). */
    uint8_t pbr;
    /* Optional high-quality resampling filter in draw.wgsl for movie draws:
     * 0: standard hardware sampler, 1: Mitchell-Netravali bicubic (4x4),
     * 2: Lanczos-3 with anti-ringing clamp (6x6). */
    uint8_t sample_filter;
} ZrGpuDrawParams;

/* Per-pixel lighting: the color programs of the scene's vertex stage (the lit variants of
 * zr_scene.h, with their point lights) evaluated for each pixel instead of each vertex, from the
 * world position and the normal of the pixel's surface (its vertices' ZrGpuSurface, the normal
 * interpolated and brought to length 1) and the vertex color c (ZrGpuSurface.base_color). The
 * result takes the place of the vertex color's red, green and blue in the texture function, its
 * lanes clamped to 0 to 255, while the alpha stays the vertex's. Everything is in the world.
 *   D = ((w0 C0 + w1 C1) + w2 C2) M + A, wk = max(0, n . Lk)
 *   P = (u0 E0 + u1 E1 + u2 E2) s, uk = max(0, n . ok) / (ok . ok), ok from the pixel to point k
 *   m = 2 n (n . t) - t with t the unit direction to the camera, qk = max(0, m . Lk) squared
 *   `squarings` times, H = (q0 C0 + q1 C1) + q2 C2, S the specular color times the highlight scale
 * and each program combines them as the vertex program of the same name does (zr_scene.cpp). */
enum {
    ZR_GPU_LIGHT_PROGRAM_LIGHT = 0,           /* P + D c */
    ZR_GPU_LIGHT_PROGRAM_HIGHLIGHT = 1,       /* the highlight program */
    ZR_GPU_LIGHT_PROGRAM_TWO_STRIPS = 2,      /* the first strip of the two-strip program */
    ZR_GPU_LIGHT_PROGRAM_REFLECTION = 3,      /* the first strip of the reflection program */
    ZR_GPU_LIGHT_PROGRAM_HIGHLIGHT_STRIP = 4, /* the second strip of the two-strip program: H S c */
    /* The vertices' own lit color (a draw lit by the vertex stage, or the map's painted light), which
     * only the shadow (ZR_GPU_LIGHT_SHADOW) changes. */
    ZR_GPU_LIGHT_PROGRAM_SHADE = 5
};
enum {
    ZR_GPU_LIGHT_POINTS = 1 << 0,      /* the point lights take part (the families ADD and ADD_ENV) */
    ZR_GPU_LIGHT_ADD_RIGID = 1 << 1,   /* the programs of the rigid ADD family */
    ZR_GPU_LIGHT_ADD_SKINNED = 1 << 2, /* the programs of the skinned ADD_ENV family */
    ZR_GPU_LIGHT_FRONT = 1 << 3,       /* the front face programs of the rigid ADD family */
    /* The shadow map (zr_gpu_shadow_receive) darkens the draw: its finished color (after the texture
     * function and the fog) is multiplied at each pixel by 1 - c d, with d the darkness of the shadows
     * (ZrGpuShadowReceive.darkness) and c the share of the filter's samples in which a caster stands
     * between the pixel and the light. Samples whose caster is the receiver's own object
     * (shadow_owner) count as lit. */
    ZR_GPU_LIGHT_SHADOW = 1 << 4,
    /* With ZR_GPU_LIGHT_SHADOW: the shadow takes away only the key light's share of the surface's
     * light, 1 - c d s, with s = (w M L) / (D M + A) per lane at the surface's normal, w the key
     * light's term max(n . l, 0), L its color, D the sum of the three lights' terms times their
     * colors, M the material color and A the ambient (the record's directions, colors, ambient and
     * material, shadow_key the key light). A surface turned away from the key light keeps its color.
     * Set for the characters and objects lit by a light set. The map, whose light is painted, has
     * the plain rule. */
    ZR_GPU_LIGHT_SHADOW_SHARE = 1 << 5,
    /* The program of six lights and the split ambient (ZR_LIGHT_PROGRAM_SIX_SPLIT of zr_scene.h) in
     * place of D: with h = (1 + n . split_axis) / 2,
     *   U = ((v0 K0 + v1 K1) + v2 K2) + A h,  V = ((w0 C0 + w1 C1) + w2 C2) + ambient_lower (1 - h),
     * vk = max(0, n . direction_more k), Kk = color_more k, and the light program is (U c + P) + V c.
     * D is U + V for the other programs. M takes no part in the light. The highlight program is the
     * routine of ZR_MATERIAL_PROGRAM_HIGHLIGHT: ((H (c S)) + P) + min(D c, 255). */
    ZR_GPU_LIGHT_SIX_SPLIT = 1 << 6,
    /* The field program (ZR_LIGHT_PROGRAM_FIELD of zr_scene.h) in place of D: D = W + A with
     * W = (w0 C0 + w1 C1) + w2 C2, no point lights, and M takes no part in the light. The light
     * program is D c, the highlight program H (c S) + min(D c, 255). */
    ZR_GPU_LIGHT_FIELD = 1 << 7
};
typedef struct ZrGpuLighting {
    float direction[3][4]; /* unit vectors from a surface toward each directional light */
    float color[3][4];     /* their colors, 1.0 full */
    float ambient[4];
    float point_position[3][4];
    float point_color[3][4]; /* 128 is full intensity at distance 1 */
    /* The material color times the multiply color, M, and in lane w the scale s of the point
     * lights: distances in the space the vertex stage lit in are those of the world over s. */
    float material[4];
    float specular[4];       /* S */
    float specular_color[4]; /* the specular color alone (the front face programs' strip) */
    float camera[4];         /* the camera's position */
    uint32_t program;        /* ZR_GPU_LIGHT_PROGRAM_ */
    uint32_t flags;          /* ZR_GPU_LIGHT_ */
    uint32_t point_count;    /* 0 to 3 */
    uint32_t squarings;
    /* The object the receiving surface belongs to (ZrGpuShadowItem.owner), 0 for none: its own
     * object casts no shadow on it. */
    uint32_t shadow_owner;
    uint32_t shadow_key; /* the key light, 0 to 2 (ZR_GPU_LIGHT_SHADOW_SHARE) */
    uint32_t unused[2];
    /* ZR_GPU_LIGHT_SIX_SPLIT: the lights 3 to 5, the lower ambient and the split axis, in the world. */
    float direction_more[3][4];
    float color_more[3][4];
    float ambient_lower[4];
    float split_axis[4];
} ZrGpuLighting;

typedef struct ZrGpuClear {
    bool clear_color, clear_depth, clear_mask;
    float r, g, b, a; /* 0..1 as stored */
    uint32_t z;       /* 0..16777215 */
    uint8_t mask;
    bool clear_outputs; /* the extra outputs of the pass are set to zero */
} ZrGpuClear;

/* How the game target is resampled to the window. The sharp filter scales each direction by
 * the largest whole factor that fits as nearest sampling would, then the rest linearly: pixel
 * edges stay crisp without the uneven pixel widths of nearest sampling at other factors. */
enum {
    ZR_PRESENT_NEAREST = 0,
    ZR_PRESENT_LINEAR = 1,
    ZR_PRESENT_SHARP = 2,
    ZR_PRESENT_BICUBIC = 3,
    ZR_PRESENT_LANCZOS = 4
};

/* Waiting for the display. */
enum {
    ZR_VSYNC_OFF = 0,     /* present at once, the picture may tear */
    ZR_VSYNC_ON = 1,      /* wait for the display's refresh */
    ZR_VSYNC_ADAPTIVE = 2 /* wait for the refresh, but present at once when a refresh was missed */
};
/* High dynamic range / wide-color presentation (video.hdr). */
enum {
    ZR_HDR_OFF = 0,  /* 8-bit SDR swapchain */
    ZR_HDR_AUTO = 1, /* HDR / wide-color swapchain when the window's display has HDR enabled */
    ZR_HDR_ON = 2,   /* HDR / wide-color swapchain whenever the surface offers one */
    ZR_HDR_COUNT = 3
};
/* Present modes of the graphics library. */
enum {
    ZR_GPU_PRESENT_FIFO = 0,         /* a queue released one picture per refresh: always available */
    ZR_GPU_PRESENT_FIFO_RELAXED = 1, /* the same, a late picture is shown at once */
    ZR_GPU_PRESENT_MAILBOX = 2,      /* the newest picture is shown at the next refresh, no tearing */
    ZR_GPU_PRESENT_IMMEDIATE = 3     /* shown at once, may tear */
};
/* The present mode for a ZR_VSYNC_ choice among the available ones, in this order of preference:
 * off: immediate, mailbox, fifo. adaptive: relaxed fifo, fifo. on: fifo. Fifo is the answer when
 * nothing preferred is available. */
int zr_gpu_present_mode_choose(int vsync, const int *available, int count);
const char *zr_gpu_present_mode_name(int mode);

/* An overlay drawn over the presented picture, in window pixels (the debug interface). */
typedef struct ZrGpuUiVertex {
    float x, y, u, v;
    uint32_t color; /* r, g, b, a bytes in memory order */
} ZrGpuUiVertex;
typedef struct ZrGpuUiCommand {
    ZrGpuTexture *texture; /* null for untextured */
    uint32_t first_index, index_count;
    int32_t base_vertex;
    int clip_x, clip_y, clip_w, clip_h;
} ZrGpuUiCommand;
typedef struct ZrGpuUiList {
    const ZrGpuUiVertex *vertices;
    uint32_t vertex_count;
    const uint32_t *indices;
    uint32_t index_count;
    const ZrGpuUiCommand *commands;
    uint32_t command_count;
} ZrGpuUiList;

/* The player's menus (zui.h): what RmlUi draws, recorded as a list of operations and drawn over
 * the presented picture, under the debug overlay. Positions are window pixels, 0 at the top left.
 * Colors are premultiplied. The operations follow RmlUi's render interface: draws into layers,
 * clip masks in a stencil buffer, layers composited with filters (docs/base/render-device.md). */
typedef struct ZrGpuStyledVertex {
    float x, y;
    uint32_t color; /* r, g, b, a bytes in memory order, premultiplied */
    float u, v;
} ZrGpuStyledVertex;
enum {
    ZR_STYLED_DRAW = 0,         /* the op's triangles, with its texture or gradient */
    ZR_STYLED_CLIP_SET,         /* the clip mask becomes the op's triangles (in the scissor area) */
    ZR_STYLED_CLIP_SET_INVERSE, /* the clip mask becomes everything but the op's triangles */
    ZR_STYLED_CLIP_INTERSECT,   /* the clip mask keeps only what the op's triangles also cover */
    ZR_STYLED_PUSH_LAYER,       /* a new layer, cleared, takes the draws */
    ZR_STYLED_COMPOSITE,        /* layer_source through the op's filters onto layer_dest */
    ZR_STYLED_POP_LAYER,        /* the layer under the top takes the draws again */
    ZR_STYLED_SAVE_TEXTURE,     /* the scissor area of the top layer is copied into the op's texture */
    ZR_STYLED_SAVE_MASK         /* the top layer becomes the mask of the next ZR_STYLED_FILTER_MASK */
};
enum {
    ZR_STYLED_FILTER_OPACITY = 0, /* value: 0 to 1 */
    ZR_STYLED_FILTER_BLUR,        /* sigma in pixels */
    ZR_STYLED_FILTER_DROP_SHADOW, /* sigma, offset, color */
    ZR_STYLED_FILTER_COLOR,       /* matrix: a 4 x 4 color matrix, column by column */
    ZR_STYLED_FILTER_MASK         /* the mask saved last */
};
typedef struct ZrGpuStyledFilter {
    int kind; /* ZR_STYLED_FILTER_ */
    float value, sigma;
    float offset[2];
    float color[4]; /* premultiplied */
    float matrix[16];
} ZrGpuStyledFilter;
enum {
    ZR_STYLED_GRADIENT_LINEAR = 0,
    ZR_STYLED_GRADIENT_RADIAL,
    ZR_STYLED_GRADIENT_CONIC,
    ZR_STYLED_GRADIENT_REPEATING_LINEAR,
    ZR_STYLED_GRADIENT_REPEATING_RADIAL,
    ZR_STYLED_GRADIENT_REPEATING_CONIC
};
#define ZR_STYLED_GRADIENT_STOPS 16
typedef struct ZrGpuStyledGradient {
    int function; /* ZR_STYLED_GRADIENT_ */
    int stop_count;
    /* Linear: the start point and the vector to the end. Radial: the center and the inverse of the
     * radii. Conic: the center and the unit vector of the start angle. In texture coordinates. */
    float p[2], v[2];
    float stop_positions[ZR_STYLED_GRADIENT_STOPS];
    float stop_colors[ZR_STYLED_GRADIENT_STOPS][4]; /* premultiplied */
} ZrGpuStyledGradient;
typedef struct ZrGpuStyledOp {
    uint8_t kind;    /* ZR_STYLED_ */
    uint8_t clip;    /* draws and composites: only where the clip mask is set */
    uint8_t replace; /* composite: replace the destination instead of blending over it */
    uint8_t scissor; /* the scissor rectangle applies */
    int scissor_x, scissor_y, scissor_w, scissor_h;
    /* Triangles of draws and clip operations. */
    uint32_t first_index, index_count;
    int32_t base_vertex;
    float translate[2];
    uint32_t transform;    /* 0: none, else 1 + the index of a matrix of the list's transforms */
    ZrGpuTexture *texture; /* draws: null for untextured. Saves: the texture written */
    uint32_t gradient;     /* draws: 0 for none, else 1 + the index of a gradient of the list */
    uint32_t layer_source, layer_dest;
    uint32_t first_filter, filter_count;
} ZrGpuStyledOp;
typedef struct ZrGpuStyledList {
    const ZrGpuStyledVertex *vertices;
    uint32_t vertex_count;
    const uint32_t *indices;
    uint32_t index_count;
    const ZrGpuStyledOp *ops;
    uint32_t op_count;
    const float *transforms; /* 16 floats each, column by column */
    uint32_t transform_count;
    const ZrGpuStyledFilter *filters;
    uint32_t filter_count;
    const ZrGpuStyledGradient *gradients;
    uint32_t gradient_count;
} ZrGpuStyledList;

typedef struct ZrGpuPresentDesc {
    int filter;                         /* ZR_PRESENT_ */
    int dest_x, dest_y, dest_w, dest_h; /* rectangle of the window in pixels, 0 size = whole window */
    const ZrGpuUiList *ui;              /* may be null */
    const ZrGpuStyledList *styled;      /* the player's menus, under ui; may be null */
    /* The picture is mixed with a copy of itself moved up by blend_lines rows of the game
     * target (a fraction for a target larger than the game's drawing space, sampled with the
     * present filter), the copy with the share blend_copy (0 to 1). Below the copy's last row it
     * adds black. 0 lines for the picture alone. Where one line of the original picture is
     * several rows of the window (blend_line_rows rows of the game target, 0 or 1 when the target
     * has the original's lines), the copy is spread over the last line of its move in up to four
     * pieces, so that it softens the finer picture as one copy softens the original's and does not
     * show as a second image. */
    float blend_lines;
    float blend_copy;
    float blend_line_rows;
    /* Noise of this many levels (0 to 1, 0 for none) added to each pixel of the picture before the
     * window rounds it to whole levels, against bands in smooth gradients (video.dither). */
    float dither;
} ZrGpuPresentDesc;

typedef struct ZrGpuInfo {
    char adapter[128];
    char backend[16];
    uint32_t max_texture_size;
} ZrGpuInfo;

/* Why zr_gpu_create gave no device. The device needs an adapter of Vulkan, Direct3D 12 or Metal that
 * offers every feature the renderer requires: compute shaders with at least ZR_GPU_MIN_STORAGE_BUFFERS
 * storage buffers per stage and workgroups of at least ZR_GPU_MIN_WORKGROUP_INVOCATIONS invocations.
 * The optional ones (immediate data, triangles as edges, timestamps) are used when the adapter has them. */
enum {
    ZR_GPU_FAIL_NONE = 0,
    ZR_GPU_FAIL_LIBRARY,    /* the graphics library did not start */
    ZR_GPU_FAIL_SURFACE,    /* the window's surface could not be made */
    ZR_GPU_FAIL_NO_ADAPTER, /* no adapter of Vulkan, Direct3D 12 or Metal was found */
    ZR_GPU_FAIL_FEATURE,    /* the adapter lacks a required feature: ZrGpuFailure.feature names it */
    ZR_GPU_FAIL_DEVICE,     /* the adapter refused to make the device */
    ZR_GPU_FAIL_SHADER_COMPILER /* Direct3D 12 was asked for and its shader compiler, which
                                 * ZrGpuFailure.feature names, is not beside the program */
};
enum { ZR_GPU_MIN_STORAGE_BUFFERS = 8, ZR_GPU_MIN_WORKGROUP_INVOCATIONS = 64 };
typedef struct ZrGpuFailure {
    int reason;        /* ZR_GPU_FAIL_ */
    char adapter[128]; /* the adapter that was refused, empty without one */
    char backend[16];  /* its backend: vulkan, dx12 or metal */
    char feature[96];  /* the missing feature or file, for ZR_GPU_FAIL_FEATURE and _SHADER_COMPILER */
} ZrGpuFailure;
/* The reason the last zr_gpu_create that returned null failed. The text of the failure is also
 * written to the log. */
void zr_gpu_last_failure(ZrGpuFailure *out);

/* Creates the device. With a native window the device can present. With null it is headless.
 * Null when the machine cannot run the renderer (see zr_gpu_last_failure). */
ZrGpuDevice *zr_gpu_create(const ZpNativeHandle *native_window, int width, int height, int backend_preference);
/* The same for a program that shows menus only: without the timers of the passes. Their results are read
 * back from the card, and for the first buffer that is read back the graphics library takes 64 MiB of
 * the program's memory. */
ZrGpuDevice *zr_gpu_create_for_menus(const ZpNativeHandle *native_window, int width, int height,
                                     int backend_preference);
void zr_gpu_destroy(ZrGpuDevice *d);
void zr_gpu_get_info(ZrGpuDevice *d, ZrGpuInfo *out);
/* Number of errors the graphics library reported since creation. */
uint64_t zr_gpu_error_count(ZrGpuDevice *d);
void zr_gpu_resize(ZrGpuDevice *d, int width, int height);
/* Lets go of the window's surface (native_window null), or takes the surface of a window in the place of
 * the one it had, for a system that takes a window's surface away and gives it another (Android,
 * zp_set_surface_callback). Without a surface the device draws and shows nothing, as without a window.
 * Returns false when the new surface could not be made. */
bool zr_gpu_set_window(ZrGpuDevice *d, const ZpNativeHandle *native_window, int width, int height);
void zr_gpu_set_vsync(ZrGpuDevice *d, bool enabled);
/* Chooses the present mode for a ZR_VSYNC_ choice (zr_gpu_present_mode_choose) and sets up the
 * window's surface again with it. The device stays. */
void zr_gpu_set_vsync_mode(ZrGpuDevice *d, int vsync);
/* The ZR_GPU_PRESENT_ mode in use, -1 without a window. */
int zr_gpu_present_mode(ZrGpuDevice *d);
/* Sets the HDR / wide-color presentation mode (ZR_HDR_), whether the window's display reports HDR
 * enabled, and the SDR paper-white luminance in nits (clamped to 80..500, default 200). Reconfigures
 * the window's surface when the desired surface format changes. */
void zr_gpu_set_hdr(ZrGpuDevice *d, int mode, bool display_hdr, float paper_white);
/* True when the window's surface is currently configured for extended linear HDR (RGBA16Float). */
bool zr_gpu_hdr_active(const ZrGpuDevice *d);

ZrGpuTexture *zr_gpu_texture_create(ZrGpuDevice *d, int width, int height, int format, int usage);
/* zr_gpu_texture_create with levels levels: level n has each side halved n times, at least 1.
 * Draws that do not ask for a level (ZrGpuDrawParams.levels) sample level 0. */
ZrGpuTexture *zr_gpu_texture_create_levels(ZrGpuDevice *d, int width, int height, int format, int usage,
                                           int levels);
/* The number of levels of a texture. */
int zr_gpu_texture_levels(const ZrGpuTexture *t);
void zr_gpu_texture_destroy(ZrGpuDevice *d, ZrGpuTexture *t);
/* Frees what the player's menus draw in, which the next present with a list makes again, and waits until the
 * memory of everything destroyed so far is given back. */
void zr_gpu_trim(ZrGpuDevice *d);
/* Draws the pictures that a list of the menus makes once and keeps as textures (a box's shadow), and takes their
 * commands out of ops, the list's own commands or a copy of them. Returns how many are left. The list can then be
 * presented any number of times, also never. */
uint32_t zr_gpu_styled_make_textures(ZrGpuDevice *d, const ZrGpuStyledList *list, ZrGpuStyledOp *ops);
void zr_gpu_texture_size(const ZrGpuTexture *t, int *width, int *height);
/* The ZR_GPU_FORMAT_ the texture was created with (ZR_GPU_FORMAT_RGBA8 for null). */
int zr_gpu_texture_format(const ZrGpuTexture *t);
/* zr_gpu_texture_create for a large target whose creation may fail: null when the size is above
 * the device's limit or the device reports an error (out of memory) while creating it.
 * ZOHAR_GPU_TARGET_LIMIT=N in the environment refuses more than N pixels (for tests). */
ZrGpuTexture *zr_gpu_texture_try_create(ZrGpuDevice *d, int width, int height, int format, int usage);
/* The drawing space of a target: draws into it take positions, and scissor rectangles, in a space
 * of this size, which the device maps onto the whole texture, so a target larger than the space
 * rasterises the same drawing at its own pixel count. A texture starts with its own size as its
 * space (one unit per pixel). */
void zr_gpu_texture_set_space(ZrGpuTexture *t, int width, int height);
void zr_gpu_texture_space(const ZrGpuTexture *t, int *width, int *height);
/* The whole factor by which a sampled texture is stored larger than its own size, the size the draws'
 * texture coordinates were computed for (an image replaced by a larger picture, zr.h): 1 for a
 * texture of its own size, the start. Texture coordinates from 0 to 1 cover the whole texture either
 * way, and the point sampling bias, given in texels of the own size, is scaled by the factor. The
 * levels are the stored texture's: a draw that asks for level n samples level n of the stored
 * texture, which has the factor's more detail than level n of the own size would have. */
void zr_gpu_texture_set_scale(ZrGpuTexture *t, int scale);
int zr_gpu_texture_scale(const ZrGpuTexture *t);
/* Marks a sampled texture as storing alpha on the 0..1 scale where 1.0 equals the console's
 * opaque 128 (standard 0..255 alpha in GPU-compressed DDS textures), rather than raw console bytes. */
void zr_gpu_texture_set_alpha_norm(ZrGpuTexture *t, bool norm);
bool zr_gpu_texture_alpha_norm(const ZrGpuTexture *t);
/* Sets the 3-bit ZrPbrRmhFlag channel-presence mask carried by a PBR RMH companion texture
 * (0 = legacy: shader reads the mask from rmh.a). Allows 2-channel RG8 / BC5 RMH textures. */
void zr_gpu_texture_set_rmh_flags(ZrGpuTexture *t, uint8_t flags);
uint8_t zr_gpu_texture_rmh_flags(const ZrGpuTexture *t);
/* Attaches optional linear PBR companion textures (tangent-space normal map and packed
 * roughness/metallic/height RGBA8 map) to a sampled diffuse texture. Null clears a companion
 * (falling back to the device's flat normal / default RMH). The caller owns the companion
 * textures and must detach them (or destroy t first) before destroying them. */
void zr_gpu_texture_set_pbr(ZrGpuDevice *d, ZrGpuTexture *t, ZrGpuTexture *normal, ZrGpuTexture *pbr_rmh);
/* The point sampling bias of a target whose side has target pixels for space units, in units of
 * the drawing space: a sample that lies exactly on a texel border takes the texel after it. At
 * one pixel per unit it is a thirty-second; another scale places the samples at multiples of
 * gcd(space, target) / target from the whole units, and the bias is a quarter of that, so that
 * it settles exact borders and moves no other sample across one. */
float zr_gpu_tie_bias(int target, int space);
/* Writes a rectangle of RGBA pixels, row by row without padding. */
void zr_gpu_texture_write(ZrGpuDevice *d, ZrGpuTexture *t, int x, int y, int width, int height, const void *pixels);
/* Writes a rectangle of RGBA pixels with a known maximum alpha byte (0..255, or <0 to scan). */
void zr_gpu_texture_write_alpha(ZrGpuDevice *d, ZrGpuTexture *t, int x, int y, int width, int height,
                                const void *pixels, int alpha_high);
/* Writes the whole of level level of a texture with levels, its size as zr_gpu_texture_create_levels says. */
void zr_gpu_texture_write_level(ZrGpuDevice *d, ZrGpuTexture *t, int level, const void *pixels);
/* Writes level level with a known maximum alpha byte for level 0 (0..255, or <0 to scan). */
void zr_gpu_texture_write_level_alpha(ZrGpuDevice *d, ZrGpuTexture *t, int level, const void *pixels, int alpha_high);
/* The device takes BC block-compressed textures (ZR_GPU_FORMAT_BC1..BC7). */
bool zr_gpu_has_bc7(ZrGpuDevice *d);
/* Writes the whole of level 0 of a block-compressed texture (ZR_GPU_FORMAT_BC1..BC7): its 4x4
 * blocks row by row (8 bytes per block for BC1/BC4, 16 bytes for BC2/BC3/BC5/BC7). */
void zr_gpu_texture_write_blocks(ZrGpuDevice *d, ZrGpuTexture *t, const void *blocks);
/* Writes the whole of level level of a block-compressed texture (ZR_GPU_FORMAT_BC1..BC7). */
void zr_gpu_texture_write_blocks_level(ZrGpuDevice *d, ZrGpuTexture *t, int level, const void *blocks);
/* Writes a part of a color texture of any format: the pixels zr_gpu_format_bytes each, row by row
 * without padding. */
void zr_gpu_texture_write_packed(ZrGpuDevice *d, ZrGpuTexture *t, int x, int y, int width, int height,
                                 const void *pixels);

/* Returns the pipeline for a state, creating it on first use. */
ZrGpuPipeline *zr_gpu_pipeline_get(ZrGpuDevice *d, const ZrGpuPipelineDesc *desc);
int zr_gpu_pipeline_count(ZrGpuDevice *d);
/* The draw programs the device's pipelines have needed: each distinct pair of vertex and fragment
 * stages of the draw shader (the vertex stage alone for the depth prepass) with its constants (the
 * second layer, the rule of whole levels, the discards, the dither), which the graphics library
 * compiles. Pipelines that differ only in fixed states (blend, depth, mask, color mask, topology,
 * formats) share a program. The count is of the programs asked for, whatever the library made or
 * kept of them. For the thread that uses the device. */
int zr_gpu_program_count(ZrGpuDevice *d);

/* The draws a session can give, for zr_gpu_warm_draw_programs: whether some are lit per pixel,
 * have a second layer, are dithered, read the ambient occlusion or are soft particles, the colour
 * format of the colour pipelines (0 for ZR_GPU_FORMAT_RGBA8, 1 for ZR_GPU_FORMAT_RGBA16F, matching
 * ZrGpuPipelineDesc.color_format), and the sets of extra outputs (bit k: kind k) of the passes
 * that draw the scene: a frame's pass has one of them, which the frame's content chooses. A set
 * the device cannot draw is left out. */
#define ZR_GPU_WARM_OUTPUT_SETS 8
typedef struct ZrGpuWarmDesc {
    uint8_t lighting;
    uint8_t second;
    uint8_t dither;
    uint8_t occlude;
    uint8_t soft_particle;
    uint8_t color_format;
    uint8_t output_set_count;
    uint8_t output_sets[ZR_GPU_WARM_OUTPUT_SETS];
    /* Optional output set used only after the 3D scene point (e.g. base-color-only pass before the
     * frame's last glow): warmed without per-pixel lighting or second layers. */
    uint8_t post_output_set;
    /* The scene is never drawn depth first (ZOHAR_ZPREPASS, zr_frame.cpp): the pipelines only that needs are left
     * out. */
    uint8_t no_depth_first;
} ZrGpuWarmDesc;
/* Builds one pipeline of each draw program that the draws of desc can need, those without discards
 * included, through zr_gpu_pipeline_get as a draw would, so that a later pipeline of one of them
 * differs from one already built only in fixed states. What the device can draw of desc is asked
 * first (zr_gpu_lighting_supported, zr_gpu_second_layers_supported, zr_gpu_outputs_supported); a
 * question not asked before builds its own pipelines there, which are not counted. between,
 * unless null, is then called with user, once before the first pipeline and after each program
 * that no pipeline had needed before, and the warm-up stops when it returns false (what was built
 * stays): the thread of a window takes its events there. It must not use the device. It is also
 * called after a pipeline that the device could not build: that one is forgotten, with the shader
 * modules and layouts made for it, its reason in the log and no warning, so that the draw that
 * needs it makes all of it again and the library reports its error to that draw, as it would
 * without the warm-up. The programs are compiled in the caller's float environment, as a draw's
 * are in that of the thread that records it, and the rounding mode of that thread changes what is
 * compiled: the caller is in that of its frames. Returns the number of programs built, and writes
 * one line to the log with it, the pipelines and the time (which includes the questions asked
 * first) when it built one, could not build one or was stopped before the end. For the thread that
 * uses the device, outside a pass. */
int zr_gpu_warm_draw_programs(ZrGpuDevice *d, const ZrGpuWarmDesc *desc, bool (*between)(void *user), void *user);
/* Returns the number of draw programs zr_gpu_warm_draw_programs will warm for desc (used to report
 * start-up compilation progress). Queries device capabilities if not already cached. */
int zr_gpu_warm_draw_program_count(ZrGpuDevice *d, const ZrGpuWarmDesc *desc);
/* Whether start-up shader warm-up is enabled on this device: true on every backend by default so
 * cold shader builds (on Direct3D 12 every session, and on Vulkan/Metal on a first run, driver
 * update or shader change) run up front instead of stalling gameplay frames, while cached Vulkan
 * and Metal runs finish in tens of milliseconds (docs/base/render-device.md has the details).
 * ZOHAR_GPU_WARM=0 in the environment disables warm-up, ZOHAR_GPU_WARM=1 forces it on. */
bool zr_gpu_warm_up_pays(ZrGpuDevice *d);

/* Adds vertices to the frame's stream and returns the index of the first one. The vertices
 * are copied before the call returns. */
uint32_t zr_gpu_vertices(ZrGpuDevice *d, const ZrGpuVertex *vertices, uint32_t count);
/* Adds vertex indices to the frame's index stream and returns the position of the first one.
 * base_vertex is added to each index (the value zr_gpu_vertices returned). Copied like the
 * vertices. */
uint32_t zr_gpu_indices(ZrGpuDevice *d, const uint32_t *indices, uint32_t count, uint32_t base_vertex);
/* Gives the ZrGpuSurface of count vertices of the frame's stream from first_vertex on (a value
 * zr_gpu_vertices returned), for the draws with ZR_GPU_OUTPUT_VERTEX. Calls of one frame name
 * increasing vertices. A vertex never given one reads an unknown value. Copied like the vertices. */
void zr_gpu_vertex_surface(ZrGpuDevice *d, uint32_t first_vertex, const ZrGpuSurface *surface, uint32_t count);
/* Gives the second-layer vertices of count vertices of the frame's stream from first_vertex on,
 * for the draws with ZrGpuPipelineDesc.second: the vertex whose texture coordinates, color and fog
 * the second layer takes at each vertex (its position is the first vertex's). Calls of one frame
 * name increasing vertices. Copied like the vertices. */
void zr_gpu_second_vertices(ZrGpuDevice *d, uint32_t first_vertex, const ZrGpuVertex *second, uint32_t count);

/* Opens a render pass. color may be null when depth_mask is given for a depth-only pass
 * (drawn with ZrGpuPipelineDesc.depth_only pipelines). */
void zr_gpu_pass_begin(ZrGpuDevice *d, ZrGpuTexture *color, ZrGpuTexture *depth_mask, const ZrGpuClear *clear);
/* A pass with extra outputs: outputs[k] the texture of the output kind k (of the target's size and
 * the kind's format, made with ZR_GPU_USAGE_TARGET) or null when the pass has none of that kind. */
void zr_gpu_pass_begin_outputs(ZrGpuDevice *d, ZrGpuTexture *color, ZrGpuTexture *const *outputs,
                               ZrGpuTexture *depth_mask, const ZrGpuClear *clear);
/* A pass that loads color (and any optional extra outputs) while binding depth_mask read-only
 * (depthReadOnly and stencilReadOnly), allowing simultaneous depth testing and sampling of
 * depth_mask via zr_gpu_set_soft_depth. Draws in this pass must not write depth or mask. */
void zr_gpu_pass_begin_depth_read_only(ZrGpuDevice *d, ZrGpuTexture *color, ZrGpuTexture *const *outputs,
                                       ZrGpuTexture *depth_mask);
/* Whether the device can draw passes with the extra outputs of a set (bit k: kind k): it tries
 * their formats and a pipeline once per set. ZOHAR_GPU_OUTPUTS=0 in the
 * environment says no (for tests of the path without them). */
bool zr_gpu_outputs_supported(ZrGpuDevice *d, int outputs);
/* Whether the device can draw with per-pixel lighting (ZrGpuPipelineDesc.lighting): it tries a
 * pipeline once. */
bool zr_gpu_lighting_supported(ZrGpuDevice *d);
/* Whether draws with a second layer (ZrGpuPipelineDesc.second) give what two draws give on this
 * device. The first call finds out: it draws a pattern of opaque strips with additive second strips
 * both ways and finds the rule by which the card turns a color into the whole levels of the target
 * (the nearest level, twelve bits of fraction with halves rounded down, or a half float and then the
 * nearest level), which the second layer then follows. Without a rule that gives the same picture it
 * takes the nearest one when no byte is more than one level off and at most one in fifty is, else it
 * says no. ZOHAR_GPU_SECOND_LAYERS=0 in the environment says no. For the thread that uses the device,
 * outside a pass. */
bool zr_gpu_second_layers_supported(ZrGpuDevice *d);
/* Whether the rule those draws follow gave the two draws' picture byte for byte; false where the
 * nearest rule was taken, and where there are no second layers. Finds out as the call above does. */
bool zr_gpu_second_layers_exact(ZrGpuDevice *d);
/* Adds lighting records for the draws recorded until the next flush or present, copied, and
 * returns the number of records given before them: a draw names record i of these with
 * ZrGpuDrawParams.lighting = returned + i + 1. */
uint32_t zr_gpu_lighting(ZrGpuDevice *d, const ZrGpuLighting *records, uint32_t count);
void zr_gpu_draw(ZrGpuDevice *d, ZrGpuPipeline *p, ZrGpuTexture *texture, int sampler, uint32_t first_vertex,
                 uint32_t count, const ZrGpuDrawParams *params);
/* Like zr_gpu_draw with the vertices that count indices of the index stream name, from first_index on. */
void zr_gpu_draw_indexed(ZrGpuDevice *d, ZrGpuPipeline *p, ZrGpuTexture *texture, int sampler, uint32_t first_index,
                         uint32_t count, const ZrGpuDrawParams *params);
void zr_gpu_pass_end(ZrGpuDevice *d);
/* Copies a whole texture to another of the same size and format. Not allowed inside a pass. */
void zr_gpu_copy(ZrGpuDevice *d, ZrGpuTexture *from, ZrGpuTexture *to);
/* Copies a rectangle of it to the same place. The rectangle is held to the texture; an empty one copies nothing. */
void zr_gpu_copy_rect(ZrGpuDevice *d, ZrGpuTexture *from, ZrGpuTexture *to, int x, int y, int width, int height);
/* Whether the device draws the edges of triangles (ZrGpuPipelineDesc.polygon_lines). An optional
 * feature of the graphics library, asked for at creation when the adapter has it.
 * ZOHAR_GPU_POLYGON_LINES=0 leaves it off, for tests of the other path. */
bool zr_gpu_polygon_lines(ZrGpuDevice *d);
/* A pass over the whole of dest that turns source into a picture for a person:
 * ZR_GPU_RESOLVE_DEPTH reads a depth and mask texture created with ZR_GPU_USAGE_SAMPLED and
 * writes a grey ramp, ZR_GPU_RESOLVE_HEAT reads the counts of ZR_GPU_VIEW_COUNT in the red
 * channel of a color texture and writes a heat ramp. params:
 *   depth: [0] 0 raw, 1 linear, 2 the depth itself in red, green and blue (high byte first, for a
 *          read back); [1] k and [2] c of the linear distance w = k / (D - c), D the
 *          depth on its 0 to 16777215 scale; [3] unused; [4] the value shown white (raw: the
 *          depth, linear: the distance), [5] the value shown black; a pixel at depth 0 (never
 *          drawn) is dark blue.
 *   heat:  [0] the count shown white.
 * Not allowed inside a pass. At most four per frame. False when the device cannot draw the pass
 * (nothing is recorded then). */
enum { ZR_GPU_RESOLVE_DEPTH = 0, ZR_GPU_RESOLVE_HEAT = 1 };
bool zr_gpu_resolve(ZrGpuDevice *d, ZrGpuTexture *dest, ZrGpuTexture *source, int kind, const float params[8]);
/* False for a pipeline of the debug views that the device could not build: its draws are skipped. */
bool zr_gpu_pipeline_valid(const ZrGpuPipeline *p);

/* Image passes: a program of its own drawn over the whole of a target, a full-screen triangle whose
 * fragment program reads up to ZR_GPU_IMAGE_INPUTS textures and a block of parameters. The source
 * is complete WGSL with an entry point vs_image for the vertices and the named fragment entry point,
 * a uniform block at group 0 binding 0 (ZR_GPU_IMAGE_UNIFORM_BYTES), a linear sampler that clamps at
 * binding 1 and the inputs at bindings 2 on, each of the kind given (ZR_GPU_IMAGE_). A depth and
 * mask texture is read through its depth alone, as a float texture that is not filtered. The
 * target is a texture made with ZR_GPU_USAGE_TARGET of the format given; the blend replaces it,
 * adds to it, multiplies it or screens over it, adding the color times one minus the target's
 * (ZR_GPU_IMAGE_). Each pass is timed as the kind given (ZR_GPU_TIMED_).
 * Null when the device cannot build the program, with a line in the log. */
enum { ZR_GPU_IMAGE_INPUTS = 8, ZR_GPU_IMAGE_UNIFORM_BYTES = 256 };
enum {
    ZR_GPU_IMAGE_FLOAT = 0,
    ZR_GPU_IMAGE_UNFILTERED = 1,
    ZR_GPU_IMAGE_DEPTH = 2,
    ZR_GPU_IMAGE_UINT = 3,
    ZR_GPU_IMAGE_STORAGE_RGBA16F = 4,
    ZR_GPU_IMAGE_SRGB = 5
};
enum { ZR_GPU_IMAGE_REPLACE = 0, ZR_GPU_IMAGE_ADD = 1, ZR_GPU_IMAGE_MULTIPLY = 2, ZR_GPU_IMAGE_SCREEN = 3 };
typedef struct ZrGpuImageProgram ZrGpuImageProgram;
ZrGpuImageProgram *zr_gpu_image_program_create(ZrGpuDevice *d, const char *source, const char *entry, int format,
                                               int blend, const int *inputs, int input_count, int timed_kind);
/* An image program that also reads the shadow map of the lit draws, at group 1 with the bindings of the
 * lighting group of lighting.wgsl: the map's parameters (ZrGpuShadowReceive) at 1, its layers at 2, the
 * owners of their casters at 3, the sampler of its gathers at 4 and the tiles around each tile at 5 and
 * 6. Its passes read what the lit draws of the same work read (zr_gpu_shadow_receive), and draw nothing
 * in work that has no lit draw. Null where the device cannot draw shadow maps. */
ZrGpuImageProgram *zr_gpu_image_program_create_shadowed(ZrGpuDevice *d, const char *source, const char *entry,
                                                        int format, int blend, const int *inputs, int input_count,
                                                        int timed_kind);
void zr_gpu_image_program_destroy(ZrGpuDevice *d, ZrGpuImageProgram *p);
/* Records a pass of the program into target with the inputs (input_count of the program, each a
 * texture made with ZR_GPU_USAGE_SAMPLED) and bytes of parameters (at most
 * ZR_GPU_IMAGE_UNIFORM_BYTES). False when a texture is missing. At most kImageUniformSlots (512)
 * passes may be recorded between two presents or flushes. */
bool zr_gpu_image_pass(ZrGpuDevice *d, ZrGpuImageProgram *p, ZrGpuTexture *target, ZrGpuTexture *const *inputs,
                       const void *uniform, int bytes);
/* zr_gpu_image_pass limited to a rectangle of the target: x, y, width and height in its pixels, held
 * within it. Nothing is recorded for an empty one. */
bool zr_gpu_image_pass_rect(ZrGpuDevice *d, ZrGpuImageProgram *p, ZrGpuTexture *target, ZrGpuTexture *const *inputs,
                            const void *uniform, int bytes, const int rect[4]);

/* Image compute passes: compute shaders over sampled and storage textures, sharing the image pass
 * uniform block at group 0 binding 0 and linear clamp sampler at binding 1, with textures at
 * bindings 2 on (each a ZR_GPU_IMAGE_ kind, including ZR_GPU_IMAGE_STORAGE_RGBA16F for write-only
 * storage outputs). Consecutive dispatches share one compute pass encoder. */
typedef struct ZrGpuImageCompute ZrGpuImageCompute;
ZrGpuImageCompute *zr_gpu_image_compute_create(ZrGpuDevice *d, const char *source, const char *entry,
                                               const int *textures, int texture_count, int timed_kind);
void zr_gpu_image_compute_destroy(ZrGpuDevice *d, ZrGpuImageCompute *p);
bool zr_gpu_image_compute_dispatch(ZrGpuDevice *d, ZrGpuImageCompute *p, ZrGpuTexture *const *textures,
                                   const void *uniform, int bytes, uint32_t gx, uint32_t gy, uint32_t gz);
/* How many programs of image passes and of image compute passes the device has made since it was
 * created, those destroyed since included and those it could not build left out. A difference of
 * zero says that no such program was made in between; it says nothing of the draws' pipelines. */
int zr_gpu_image_program_count(ZrGpuDevice *d);
/* Opens/closes a parallel compilation window for zr_gpu_image_program_create /
 * zr_gpu_image_compute_create across worker threads (pre-creates shared uniform buffer and
 * replaces per-call validation error scopes with one outer scope). */
void zr_gpu_image_parallel_begin(ZrGpuDevice *d);
int zr_gpu_image_parallel_end(ZrGpuDevice *d);

/* Runs the recorded work. This and zr_gpu_present end a frame: they wait until the device
 * has finished the frame two frames back, so that queued work stays bounded. */
void zr_gpu_flush(ZrGpuDevice *d);
/* Submits pending texture/buffer queue writes immediately (when no draw commands are queued) and
 * optionally polls the previous upload batch so staging memory stays bounded during large bursts. */
void zr_gpu_flush_uploads(ZrGpuDevice *d, bool wait_previous);
/* Runs the recorded work and reads RGBA pixels back. Slow: for captures and tests. */
int zr_gpu_read(ZrGpuDevice *d, ZrGpuTexture *from, int x, int y, int width, int height, void *rgba_out);
/* zr_gpu_read of a texture of any color format: the pixels as stored, zr_gpu_format_bytes each,
 * row by row without padding. */
int zr_gpu_read_raw(ZrGpuDevice *d, ZrGpuTexture *from, int x, int y, int width, int height, void *out);
/* Runs the recorded work and shows the game target in the window. Z_ERROR_BUSY when the frame was skipped. */
int zr_gpu_present(ZrGpuDevice *d, ZrGpuTexture *game_target, const ZrGpuPresentDesc *desc);
/* Hands the work recorded so far to the device without ending the frame, for a wait before zr_gpu_present. Does
 * nothing without a window. */
void zr_gpu_submit_scene(ZrGpuDevice *d);
/* Draws what zr_gpu_present would show into an image of the window's size and reads it back as
 * RGBA, row by row from the top: nothing is presented. width and height tell the window's size
 * (rgba_out may be null to ask only for it, else it holds width * height * 4 bytes). Slow: for
 * captures. Z_ERROR_UNSUPPORTED without a window. */
int zr_gpu_present_read(ZrGpuDevice *d, ZrGpuTexture *game_target, const ZrGpuPresentDesc *desc, int *width,
                        int *height, void *rgba_out);

/* The kinds of pass whose device time ZrGpuStats gives: passes with depth (the game target and the
 * auxiliary targets), passes without depth, the passes of the shadow maps, the debug views' passes,
 * and the pass that draws the picture into the window. */
enum {
    ZR_GPU_TIMED_DEPTH,
    ZR_GPU_TIMED_FLAT,
    ZR_GPU_TIMED_SHADOW,
    ZR_GPU_TIMED_VIEWS,
    ZR_GPU_TIMED_PRESENT,
    ZR_GPU_TIMED_OCCLUSION, /* the image passes of the ambient occlusion (zr_picture.h) */
    ZR_GPU_TIMED_GLOW,      /* the image passes of the light of the glowing parts and their bloom */
    ZR_GPU_TIMED_ANTIALIAS, /* the image passes of the anti-aliasing (SMAA, TAA) */
    ZR_GPU_TIMED_REFLECT,   /* the image passes of the screen-space reflections (zr_reflect.h) */
    ZR_GPU_TIMED_CONTACT,   /* the image passes of the contact shadows (zr_contact.h) */
    ZR_GPU_TIMED_BOUNCE,    /* the image passes of the light the scenery throws on lit surfaces (zr_bounce.h) */
    ZR_GPU_TIMED_KINDS
};

/* Counters of the work the layer encoded between two presents (or flushes), for the inspector. */
typedef struct ZrGpuStats {
    uint32_t draws_recorded;  /* draws given to the layer */
    uint32_t draws;           /* draw calls encoded, after joining draws that continue each other */
    uint32_t passes;          /* render passes */
    uint32_t pipeline_sets;   /* pipeline changes */
    uint32_t bind_group_sets; /* uniform and texture group changes */
    uint32_t scissor_sets;    /* scissor rectangle changes */
    uint32_t uniform_blocks;  /* distinct draw parameter blocks */
    uint64_t vertex_bytes, index_bytes, uniform_bytes; /* uploaded */
    uint32_t textures;                                 /* textures that exist at the present */
    uint64_t texture_bytes;                            /* their size */
    uint64_t buffer_bytes;                             /* size of the layer's own buffers */
    /* Measured once at device creation: the rate of one upload of a few megabytes through the
     * path the frames use, in MiB per second. */
    uint32_t upload_rate_mib_s;
    uint64_t texture_write_bytes; /* texture pixels uploaded */
    /* Of vertex_bytes and index_bytes, the bytes not sent because the buffer already held them
     * from the frame before. */
    uint64_t upload_skipped_bytes;
    /* Compute work. storage_bytes: bytes given to zr_gpu_buffer_write_changed, of which
     * storage_skipped_bytes were not sent because the buffer held them already. buffer_write_bytes:
     * bytes written with zr_gpu_buffer_write (sent whole). */
    uint64_t storage_bytes, storage_skipped_bytes, buffer_write_bytes;
    uint32_t compute_dispatches; /* dispatches recorded into the frames' work */
    /* The device time of the last timed span of dispatches whose result has come back (it comes
     * one or two frames late), in nanoseconds. 0 without timestamps or before the first. */
    uint64_t compute_ns;
    /* The device time of the passes of the frames whose times have come back (two or three frames
     * late), summed since the device was made, in nanoseconds: by kind of pass (ZR_GPU_TIMED_),
     * the longest pass of each frame, and each frame's span from the start of its first pass to the
     * end of its last, which holds the gaps between passes too. timed_frames counts those frames
     * and timed_passes their passes. All 0 without timestamps. */
    uint64_t timed_frames, timed_passes;
    uint64_t timed_ns[ZR_GPU_TIMED_KINDS];
    uint64_t timed_longest_ns, timed_span_ns;
} ZrGpuStats;
/* Below this upload rate the layer warns that its upload memory is not in host memory. */
enum { ZR_GPU_SLOW_UPLOAD_MIB_S = 512 };
/* The counters of the last present or flush of any device. Safe from any thread. */
void zr_gpu_last_stats(ZrGpuStats *out);
/* Summed wall time of the frame's phases (bench summary): encoding, asking the window for its
 * picture, the queue submit, the present call, the wait for the device, and the graphics library's own
 * encoding of the calls when an encoder is finished. Nothing is timed until
 * zr_gpu_set_phase_timing(true); the sums stay zero while it is off. Safe from any thread. */
enum {
    ZR_GPU_PHASE_ENCODE,
    ZR_GPU_PHASE_ACQUIRE,
    ZR_GPU_PHASE_SUBMIT,
    ZR_GPU_PHASE_PRESENT,
    ZR_GPU_PHASE_WAIT,
    ZR_GPU_PHASE_FINISH,
    ZR_GPU_PHASES
};
void zr_gpu_set_phase_timing(bool on);
void zr_gpu_phase_ns(uint64_t out[ZR_GPU_PHASES]);
/* Controls GPU pass timestamp queries: 0 disables pass timestamps (zero overhead during normal
 * play); N > 0 samples 1 out of every N frames. Safe from any thread. */
void zr_gpu_set_pass_timing(uint32_t every_n_frames);
/* Returns -1 if zr_gpu_set_pass_timing has never been called, 0 if disabled, 1 if enabled. */
int zr_gpu_pass_timing_state(void);
/* The time spent in the larger uploads (vertex, index and parameter streams, buffers and
 * textures, each write of at least ZR_GPU_TIMED_UPLOAD_BYTES), summed over every device since
 * the start. Running totals, read by differences. Safe from any thread. The time of a write is
 * the copy and whatever the graphics library waits for inside the call: it drops far below
 * ZR_GPU_SLOW_UPLOAD_MIB_S when the upload memory lands in the slow mappable window of video
 * memory, and also, with fast upload memory, while other programs keep the graphics card or the
 * processor busy (measured: 13 MiB/s with three other game processes drawing on the card, on a
 * device whose probe at creation took 10,593 MiB/s). zr_gpu_upload_probe_mib_s tells the two
 * apart. */
enum { ZR_GPU_TIMED_UPLOAD_BYTES = 32 * 1024 };
typedef struct ZrGpuUploadTiming {
    uint64_t writes, bytes, ns;
} ZrGpuUploadTiming;
void zr_gpu_upload_timing(ZrGpuUploadTiming *out);
/* The rate of the upload probe of the last device created (ZrGpuStats.upload_rate_mib_s), at
 * least 1 once a device exists, 0 before. A single write timed on a device that nothing uses
 * yet: the speed of the upload memory itself. Safe from any thread. */
uint32_t zr_gpu_upload_probe_mib_s(void);
/* Before the program ends: the compiled shaders of this run are on the disk when it returns, where the program
 * itself keeps them for the next start (Android, base/render/gpu/zr_vk_cache.h). Elsewhere the driver keeps them
 * and this does nothing. */
void zr_gpu_keep_programs(void);

/* ---- Compute ----
 * Work outside the drawing: compute shaders (WGSL) over storage buffers. The calls below are
 * for tools and tests: a run waits until the device has finished it. */

/* What the device offers for compute work, from the adapter's limits that the device was
 * created with. */
typedef struct ZrGpuComputeCaps {
    bool timestamps;                       /* the device time of a compute pass can be measured */
    uint32_t max_storage_buffers;          /* storage buffers one shader stage may bind */
    uint64_t max_storage_binding_bytes;    /* bytes one storage buffer binding may span */
    uint64_t max_buffer_bytes;             /* bytes of one buffer */
    uint64_t max_uniform_binding_bytes;    /* bytes one uniform buffer binding may span */
    uint32_t storage_offset_alignment;     /* alignment of a storage binding's offset */
    uint32_t max_bind_groups;              /* bind groups of one pipeline */
    uint32_t max_bindings_per_group;       /* bindings of one bind group */
    uint32_t max_workgroup_size_x;         /* invocations along x of one workgroup */
    uint32_t max_workgroup_invocations;    /* invocations of one workgroup */
    uint32_t max_workgroups_per_dimension; /* workgroups of one dispatch along each axis */
    uint32_t max_workgroup_storage_bytes;  /* workgroup memory of one workgroup */
} ZrGpuComputeCaps;
void zr_gpu_compute_caps(ZrGpuDevice *d, ZrGpuComputeCaps *out);

typedef struct ZrGpuBuffer ZrGpuBuffer;
typedef struct ZrGpuCompute ZrGpuCompute;
/* A storage buffer of size bytes (a multiple of 4), zero at creation. Null when the device has
 * no compute or the size exceeds its limits. */
ZrGpuBuffer *zr_gpu_buffer_create(ZrGpuDevice *d, uint64_t size);
/* Frees the buffer once the work submitted so far no longer needs it. */
void zr_gpu_buffer_destroy(ZrGpuDevice *d, ZrGpuBuffer *b);
uint64_t zr_gpu_buffer_size(const ZrGpuBuffer *b);
/* Writes bytes at an offset (both multiples of 4). The write lands before the next run. */
void zr_gpu_buffer_write(ZrGpuDevice *d, ZrGpuBuffer *b, uint64_t offset, const void *data, uint64_t size);
/* Runs the recorded work and reads bytes back (offset and size multiples of 4). Slow. */
int zr_gpu_buffer_read(ZrGpuDevice *d, ZrGpuBuffer *b, uint64_t offset, uint64_t size, void *out);
/* A compute pipeline from WGSL source and the name of its entry point. Its storage buffers are
 * the bindings 0, 1, ... of group 0, in the order the runs give them. Null when the source does
 * not compile (the log has the reason). */
ZrGpuCompute *zr_gpu_compute_create(ZrGpuDevice *d, const char *source, const char *entry);
void zr_gpu_compute_destroy(ZrGpuDevice *d, ZrGpuCompute *c);
/* Runs the recorded work, then one dispatch of groups_x * groups_y * groups_z workgroups over
 * the buffers, and waits until the device has finished it. With device_ns not null and
 * ZrGpuComputeCaps.timestamps set, writes the time the dispatch took on the device in
 * nanoseconds (0 without timestamps). Z_OK, or an error when the work could not be submitted. */
int zr_gpu_compute_run(ZrGpuDevice *d, ZrGpuCompute *c, ZrGpuBuffer *const *buffers, int buffer_count,
                       uint32_t groups_x, uint32_t groups_y, uint32_t groups_z, uint64_t *device_ns);

/* ---- Compute work inside the frames ----
 * For the render services: dispatches recorded with the draws, which run in the order of the
 * recorded work when it is encoded, and draws that read what they wrote. */

/* What else a buffer of zr_gpu_buffer_create_for serves besides compute work. */
enum { ZR_GPU_BUFFER_VERTEX = 1 << 0, ZR_GPU_BUFFER_INDEX = 1 << 1 };
/* A storage buffer that draws can also take their vertices (ZR_GPU_BUFFER_VERTEX, in the layout
 * of ZrGpuVertex or of ZrGpuSurface) or their indices (ZR_GPU_BUFFER_INDEX, 32-bit) from. */
ZrGpuBuffer *zr_gpu_buffer_create_for(ZrGpuDevice *d, uint64_t size, int uses);
/* zr_gpu_buffer_write that leaves out the blocks of 16 KiB the buffer already holds from the
 * writes made through this call: a frame whose parameters did not change sends nothing. */
void zr_gpu_buffer_write_changed(ZrGpuDevice *d, ZrGpuBuffer *b, uint64_t offset, const void *data, uint64_t size);
/* Copies bytes between buffers in a submission of its own, made at once: work recorded later
 * and writes made later see the copy, earlier submitted work does not. For growing a buffer. */
void zr_gpu_buffer_copy_now(ZrGpuDevice *d, ZrGpuBuffer *from, uint64_t from_offset, ZrGpuBuffer *to,
                            uint64_t to_offset, uint64_t size);
/* Records one dispatch over the buffers (bindings 0, 1, ... of group 0) after the work recorded
 * so far. It ends an open render pass. timing: bit 0 starts a span measured on the device
 * (ZrGpuStats.compute_ns) at this dispatch, bit 1 ends it after this dispatch. */
void zr_gpu_compute_record(ZrGpuDevice *d, ZrGpuCompute *c, ZrGpuBuffer *const *buffers, int buffer_count,
                           uint32_t groups_x, uint32_t groups_y, uint32_t groups_z, int timing);
/* zr_gpu_draw_indexed with the vertices and the indices of two buffers of
 * zr_gpu_buffer_create_for in place of the frame's streams. base_vertex is added to every index
 * read. */
void zr_gpu_draw_indexed_from(ZrGpuDevice *d, ZrGpuPipeline *p, ZrGpuTexture *texture, int sampler,
                              ZrGpuBuffer *vertices, ZrGpuBuffer *indices, uint32_t first_index, uint32_t count,
                              int32_t base_vertex, const ZrGpuDrawParams *params);
/* A read of size bytes (a multiple of 4) of a buffer of zr_gpu_buffer_create_for that nothing
 * waits for: the copy is recorded after the work recorded so far, and once the device has run
 * it (a frame or two later) the bytes can be taken. Returns a ticket, or 0 when the read cannot
 * be made. A ticket that is not taken is given up when every read-back buffer is in use. */
/* zr_gpu_draw_indexed_from for a pipeline with ZR_GPU_OUTPUT_VERTEX: surface holds a ZrGpuSurface
 * for every vertex of vertices, at the same place. For a pipeline with ZrGpuPipelineDesc.second,
 * the second-layer vertex of vertex v lies at second_first + v of vertices. */
void zr_gpu_draw_indexed_from_surface(ZrGpuDevice *d, ZrGpuPipeline *p, ZrGpuTexture *texture, int sampler,
                                      ZrGpuBuffer *vertices, ZrGpuBuffer *surface, ZrGpuBuffer *indices,
                                      uint32_t first_index, uint32_t count, int32_t base_vertex,
                                      uint32_t second_first, const ZrGpuDrawParams *params);
uint64_t zr_gpu_readback_record(ZrGpuDevice *d, ZrGpuBuffer *b, uint64_t offset, uint64_t size);
/* Takes the bytes of a ticket into out (at most size bytes): Z_OK once they came back,
 * Z_ERROR_BUSY while they have not, another error when the read failed or the ticket is unknown
 * (taken, given up, or never made). wait: waits for the device when the copy was submitted. */
int zr_gpu_readback_take(ZrGpuDevice *d, uint64_t ticket, void *out, uint64_t size, int wait);

/* ---- Shadow maps ----
 * The depth of the scene seen from a directional light, in up to ZR_GPU_SHADOW_CASCADES layers of
 * one texture (cascades: each covers a part of the view at its own scale), with the object the
 * nearest caster of each texel belongs to in a second texture of the same layers, drawn by depth
 * passes of their own before the frame's passes, and read by the draws with a lighting record
 * (ZrGpuLighting) of the same encode, which darken where a caster stands between a pixel and the
 * light. */
enum { ZR_GPU_SHADOW_CASCADES = 4 };

/* The objects whose ground the shadow map's parameters hold (ZrGpuShadowReceive.floors). */
enum { ZR_GPU_SHADOW_FLOORS = 256 };

/* A caster's vertex in the buffers its draws read (zr_gpu_buffer_create_for with
 * ZR_GPU_BUFFER_VERTEX): its position in the block's space, its texture coordinates s and t before
 * the window of its material, and for a skinned block four indices into its item's matrices (255
 * unused) and their weights. */
typedef struct ZrGpuShadowVertex {
    float position[3];
    float s, t;
    uint8_t joints[4];
    float weights[4];
} ZrGpuShadowVertex;

/* How a caster's vertices reach the world: through its joints, then through its matrix. */
enum { ZR_GPU_SHADOW_MIRROR_Y = 1 };
typedef struct ZrGpuShadowItem {
    float matrix[16];    /* the block's space to the world, rows first, a point is a row vector */
    uint32_t first_bone; /* the item's first matrix among those given with zr_gpu_shadow_casters */
    uint32_t bone_count; /* 0 for a rigid block */
    uint32_t joint_mode; /* joints per vertex: 1, 2 or 4 (the scene's rules of each), 0 for none */
    uint32_t flags;      /* ZR_GPU_SHADOW_ */
    uint32_t owner;      /* the object the caster belongs to, 0 for none */
    uint32_t unused[3];
} ZrGpuShadowItem;

/* One caster draw: its item, the cascade it is drawn into, and for a draw cut by its texture's alpha
 * the test (ZR_ATEST_, ZR_ATEST_ALWAYS for none) with its reference and the coordinates of its
 * texture: u = (s + scroll[0]) * window[0] + window[1], v = (t + scroll[1]) * window[2] + window[3]. */
typedef struct ZrGpuShadowDraw {
    uint32_t item, cascade, alpha_test, alpha_ref;
    float window[4];
    float scroll[4];
} ZrGpuShadowDraw;

enum { ZR_GPU_SHADOW_CELLS = 64 };
/* What the lit draws read of the shadow map. Each cascade maps the world to its clip space: x and
 * y from -1 to 1 across the map (y up), z from 0 at the light to 1. texel[k] is the size of one
 * texel of cascade k in the world, its normal offset in texels, its depth bias, and the spacing in
 * texels of the filter's 4 x 4 samples (each a bilinear comparison of 2 x 2 texels, weighted as a
 * Gaussian), 0 for a single sample. direction points from a surface toward the light. view: the
 * camera's view axis, and in lane w minus its product with the camera's position, so that a point's
 * depth in the view is view . p + w. The shadows fade out from the depth fade[0] to fade[1], where
 * they end. darkness: the share of a receiver's color a shadow takes away, 0 to 1
 * (ZR_GPU_LIGHT_SHADOW). */
typedef struct ZrGpuShadowReceive {
    float matrix[ZR_GPU_SHADOW_CASCADES][16];
    float texel[ZR_GPU_SHADOW_CASCADES][4];
    float direction[4]; /* toward the light in 0..2; bit k of lane 3 is 1 when cascade k has static receivers */
    float view[4];
    float fade[4]; /* and in lanes 2 and 3 how far below its caster's ground a receiver keeps the whole
                    * shadow and the length over which it fades out below that */
    float darkness;
    float cascades; /* the number in use, 0 for none */
    float size;     /* texels along a side */
    float up;       /* 1 when the world's y grows upward, -1 when downward */
    /* The ground of each casting object, by its number less 1 (ZrGpuShadowItem.owner): the y of its
     * lowest point. A receiver below it by more than fade[2] keeps less of the object's shadow. */
    float floors[ZR_GPU_SHADOW_FLOORS];
    /* The map's layer may hold only the part of cascade k in which its casters stand (its window), at the texel size of a
     * larger map: the whole cascade in the layer's coordinates (its centre u and v, half its side), 0 for half its side
     * when the layer holds all of it, below 0 when the cascade has no caster and its layer is not drawn, and the texels a
     * layer of the whole cascade would have along a side. A point of the cascade beside its window is lit. */
    float window[ZR_GPU_SHADOW_CASCADES][4];
    /* The rectangle across the light outside which no caster shadows anything: reach[i] . (p, 1) runs from -1 to 1 across
     * it along each of its sides. All 0: it is not known, and every point is looked up. */
    float reach[2][4];
    /* The rectangle as a grid of ZR_GPU_SHADOW_CELLS a side, a bit for each cell on which a shadow may fall, row by row
     * from the side -1 of reach[1] on and from reach[0]'s in each. */
    uint32_t cells[ZR_GPU_SHADOW_CELLS][ZR_GPU_SHADOW_CELLS / 32];
} ZrGpuShadowReceive;

typedef struct ZrGpuShadowMap ZrGpuShadowMap;
/* Whether the device can draw and read shadow maps: it tries the pipelines once. */
bool zr_gpu_shadows_supported(ZrGpuDevice *d);
/* A shadow map of size x size texels and layers cascades (32-bit depth), or null.
 * Uses 8-bit owner IDs by default (wide_owners = false); pass wide_owners = true when >255 casters exist. */
ZrGpuShadowMap *zr_gpu_shadow_map_create(ZrGpuDevice *d, int size, int layers);
ZrGpuShadowMap *zr_gpu_shadow_map_create_for(ZrGpuDevice *d, int size, int layers, bool wide_owners);
void zr_gpu_shadow_map_destroy(ZrGpuDevice *d, ZrGpuShadowMap *map);
/* The bytes the map takes in video memory. */
uint64_t zr_gpu_shadow_map_bytes(const ZrGpuShadowMap *map);
/* The data of the caster draws until the next flush or present, copied: the cascades' matrices
 * (16 floats each, as ZrGpuShadowReceive.matrix), the items, their joint matrices (16 floats each,
 * the first three lanes of each row read) and the draws. */
void zr_gpu_shadow_casters(ZrGpuDevice *d, const float *cascades, uint32_t cascade_count, const ZrGpuShadowItem *items,
                           uint32_t item_count, const float *bones, uint32_t bone_count, const ZrGpuShadowDraw *draws,
                           uint32_t draw_count);
/* A depth pass into one layer of the map, cleared to the far side. Ended by zr_gpu_pass_end. */
void zr_gpu_shadow_pass_begin(ZrGpuDevice *d, ZrGpuShadowMap *map, int layer);
/* Draws the triangles of count indices of a caster's buffers from first_index on with the draw
 * record draw of zr_gpu_shadow_casters. alpha_texture: the texture its alpha test reads, or null for
 * a draw without one. */
void zr_gpu_shadow_draw(ZrGpuDevice *d, ZrGpuBuffer *vertices, ZrGpuBuffer *indices, uint32_t first_index,
                        uint32_t count, int32_t base_vertex, uint32_t draw, ZrGpuTexture *alpha_texture, int sampler);
/* Keeps, for each of the first layers of the map, the nearest depth of each of its tiles (128 a
 * side), which the lit draws read to skip the filter where no caster lies in front of a pixel. After
 * the depth passes of those layers. */
void zr_gpu_shadow_tiles(ZrGpuDevice *d, ZrGpuShadowMap *map, int layers);
/* A depth-only pass into one layer of the map's first-static-receiver depth buffer, cleared to the
 * far side. Records the nearest opaque static-map surface behind the dynamic casters so dynamic
 * shadows do not pass through solid map geometry (benches, tables, walls) onto surfaces behind it.
 * Must run after zr_gpu_shadow_tiles. Ended by zr_gpu_pass_end. */
void zr_gpu_shadow_receiver_pass_begin(ZrGpuDevice *d, ZrGpuShadowMap *map, int layer);
/* Limits the receiver pass just begun to a rectangle of texels within the layer: x, y, width, height. */
void zr_gpu_shadow_receiver_scissor(ZrGpuDevice *d, const int rect[4]);
/* Draws a static-map receiver mesh into the open receiver depth pass using a draw record of
 * zr_gpu_shadow_casters. */
void zr_gpu_shadow_receiver_draw(ZrGpuDevice *d, ZrGpuBuffer *vertices, ZrGpuBuffer *indices, uint32_t first_index,
                                 uint32_t count, int32_t base_vertex, uint32_t draw, ZrGpuTexture *alpha_texture,
                                 int sampler);
/* The map and its parameters that the lit draws read from now on, through every flush, until the
 * next call, or null for none. */
void zr_gpu_shadow_receive(ZrGpuDevice *d, ZrGpuShadowMap *map, const ZrGpuShadowReceive *receive);
/* The ambient occlusion factor and half-size distance textures (zr_picture::occlusion_result) and
 * depth mapping (k, c, half-size cell step) that draws with ZrGpuPipelineDesc.occlude read from
 * now on, until the next call, or null for none. */
void zr_gpu_set_occlusion(ZrGpuDevice *d, ZrGpuTexture *factor, ZrGpuTexture *distance, float k, float c, float cell);
/* The depth texture (created with ZR_GPU_USAGE_SAMPLED) and linearisation parameters (k, c, fade
 * distance in world units) that draws with ZrGpuPipelineDesc.soft_particle read from now on, until
 * the next call, or null for none. Must be bound read-only (zr_gpu_pass_begin_depth_read_only) in
 * passes that execute soft_particle draws. */
void zr_gpu_set_soft_depth(ZrGpuDevice *d, ZrGpuTexture *depth, float k, float c, float fade_distance);

ZOHAR_EXTERN_C_END

#endif
