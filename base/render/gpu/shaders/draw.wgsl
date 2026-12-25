// Rasterisation of screen-space vertices with the original's texture functions,
// alpha test and fog. Alpha values are on the original scale: 128 is 1.0.

struct Draw {
    target_space: vec4f,  // target width, target height, space_x, space_y
    bias: vec4f,          // layer 1 point sampling bias (xy), layer 2 point sampling bias (zw), in texels
    levels: vec4f,        // a texture with smaller levels (ZrGpuTextureLevels): k, scale, the highest level (negative: the nearest level; 0: level 0 alone, or the card's level when w is negative), the factor on q; for the card's level (w -1): the bias in x and the card's level where the levels start in y
    light: vec4u,         // the draw's lighting record in x (lighting.wgsl), read only by the programs that light each pixel; the blend's part in y (blend_part); the second layer's lighting record + 1 in z (0 for none); the share of the surface's reflection strip in w (reflect_of) and contact ID in high 16 bits
    packed0: vec4u,       // x: layer 1 packed modes+flags_lo; y: layer 1 flags_w (premultiply, whole, hdr, pbr, normal/rmh, luma); z: layer 1 fog_rgb (bits 0..23) + fix (bits 24..31); w: layer 2 packed modes+flags
    packed1: vec4u,       // x: layer 2 fog_rgb (bits 0..23) + fix (bits 24..31); yzw: reserved
}

fn draw_tfx() -> u32 { return draw.packed0.x & 3u; }
fn draw_tcc() -> u32 { return (draw.packed0.x >> 2u) & 1u; }
fn draw_alpha_test() -> u32 { return (draw.packed0.x >> 3u) & 7u; }
fn draw_textured() -> u32 { return (draw.packed0.x >> 6u) & 3u; }
fn draw_alpha_ref() -> u32 { return (draw.packed0.x >> 8u) & 255u; }
fn draw_fog_on() -> bool { return (draw.packed0.x & (1u << 16u)) != 0u; }
fn draw_atest_invert() -> bool { return (draw.packed0.x & (1u << 17u)) != 0u; }
fn draw_alpha_aa() -> u32 { return (draw.packed0.x >> 18u) & 3u; }
fn draw_rmh_flags() -> u32 { return (draw.packed0.x >> 20u) & 7u; }
fn draw_sample_filter() -> u32 { return (draw.packed0.x >> 23u) & 3u; }
fn draw_modes() -> vec4u { return vec4u(draw_tfx(), draw_tcc(), draw_alpha_test(), draw_alpha_ref()); }
fn draw_flags_w() -> u32 { return draw.packed0.y; }
fn draw_fog_rgb() -> vec3f {
    let w = draw.packed0.z;
    return vec3f(f32(w & 255u), f32((w >> 8u) & 255u), f32((w >> 16u) & 255u)) / 255.0;
}
fn draw_fix() -> f32 { return f32((draw.packed0.z >> 24u) & 255u) / 128.0; }

fn draw_second_tfx() -> u32 { return draw.packed0.w & 3u; }
fn draw_second_tcc() -> u32 { return (draw.packed0.w >> 2u) & 1u; }
fn draw_second_alpha_test() -> u32 { return (draw.packed0.w >> 3u) & 7u; }
fn draw_second_textured() -> u32 { return (draw.packed0.w >> 6u) & 3u; }
fn draw_second_alpha_ref() -> u32 { return (draw.packed0.w >> 8u) & 255u; }
fn draw_second_fog_on() -> bool { return (draw.packed0.w & (1u << 16u)) != 0u; }
fn draw_second_premultiply() -> u32 { return (draw.packed0.w >> 17u) & 3u; }
fn draw_second_whole() -> bool { return (draw.packed0.w & (1u << 19u)) != 0u; }
fn draw_second_blend() -> u32 { return (draw.packed0.w >> 20u) & 3u; }
fn draw_second_write_alpha() -> bool { return (draw.packed0.w & (1u << 22u)) != 0u; }
fn draw_second_modes() -> vec4u {
    return vec4u(draw_second_tfx(), draw_second_tcc(), draw_second_alpha_test(), draw_second_alpha_ref());
}
fn draw_second_fog_rgb() -> vec3f {
    let w = draw.packed1.x;
    return vec3f(f32(w & 255u), f32((w >> 8u) & 255u), f32((w >> 16u) & 255u)) / 255.0;
}
fn draw_second_fix() -> f32 { return f32((draw.packed1.x >> 24u) & 255u) / 128.0; }

// The draw has a second layer (ZrGpuPipelineDesc.second), set when the pipeline is made: the
// fragment stage adds it over the first layer's color as the target stores it.
override SECOND_LAYER: bool = false;

// How the card turns a color written to the target into whole levels of 255, which the second layer
// takes over: 0 the nearest level, 1 the color cut to twelve bits of fraction and halves rounded
// down, 2 the color cut to a half float (eleven significant bits, toward zero) and then the nearest
// level, for cards whose fragment stage hands its color on as half floats (AMD's with Mesa). The device
// finds the rule of its card when it is made (zr_gpu_second_layers_supported).
override LEVEL_RULE: u32 = 0u;

// The draw may discard pixels: its alpha test or the part of its blend (blend_part) leaves some
// out. A pipeline made without (zr_gpu.cpp) keeps no discard, so that the card tests the depth before
// the fragment stage runs and hidden pixels cost nothing.
override DISCARDS: bool = true;

// Noise of less than one level is added to the color (ZrGpuPipelineDesc.dither, video.dither), so
// that a smooth gradient does not round into bands in the 8-bit target.
override DITHER: bool = false;

// Interleaved gradient noise (Jimenez 2014): a value from 0 to 1 for a pixel that differs from its
// neighbours' in every direction, so that noise of it below one level shows no pattern. The same
// at every frame, so that a still picture does not shimmer.
fn gradient_noise(p: vec2f) -> f32 {
    return fract(52.9829189 * fract(dot(floor(p), vec2f(0.06711056, 0.00583715))));
}

// The whole level of 255 that the target stores for a color from 0 to 1, by LEVEL_RULE.
fn stored_level(x: vec4f) -> vec4f {
    let c = clamp(x, vec4f(0.0), vec4f(1.0));
    if (LEVEL_RULE == 1u) {
        return ceil(floor(c * 4096.0) / 4096.0 * 255.0 - 0.5);
    }
    if (LEVEL_RULE == 2u) {
        return round(bitcast<vec4f>(bitcast<vec4u>(c) & vec4u(0xFFFFE000u)) * 255.0);
    }
    return round(c * 255.0);
}

@group(0) @binding(0) var<uniform> draw: Draw;
@group(1) @binding(0) var tex: texture_2d<f32>;
@group(1) @binding(1) var samp: sampler;
// The second layer's texture (white without one).
@group(1) @binding(2) var tex2: texture_2d<f32>;
@group(1) @binding(3) var samp2: sampler;
// Optional linear PBR companion maps (1x1 flat normal / empty RMH fallback when absent).
@group(1) @binding(4) var normal_tex: texture_2d<f32>;
@group(1) @binding(5) var pbr_rmh_tex: texture_2d<f32>;

const DRAW_FLAG_PBR: u32 = 16u;
const DRAW_FLAG_HAS_NORMAL_MAP: u32 = 32u;
const DRAW_FLAG_HAS_PBR_RMH: u32 = 64u;
const DRAW_FLAG_NORMAL_MAP_RG: u32 = 128u;
const PBR_RMH_HAS_ROUGHNESS: u32 = 1u;
const PBR_RMH_HAS_METALLIC: u32 = 2u;
const PBR_RMH_HAS_HEIGHT: u32 = 4u;

struct VertexIn {
    @location(0) position: vec4f,   // x, y, z, q
    @location(1) uv: vec2f,
    @location(2) color: vec4f,
    @location(3) fog: f32,
}

struct VertexOut {
    @invariant @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) @interpolate(linear) color: vec4f,
    @location(2) @interpolate(linear) fog: f32,
    // The second layer's texture coordinates, color and fog (zero without one).
    @location(3) uv2: vec2f,
    @location(4) @interpolate(linear) color2: vec4f,
    @location(5) @interpolate(linear) fog2: f32,
    // The perspective term q, which the original's rasteriser interpolated across the triangle in
    // screen space and took the level of a texture with smaller levels from.
    @location(6) @interpolate(linear) q: f32,
}

// The second-layer vertex beside a vertex: its texture coordinates, color and fog. Its position is
// the vertex's own.
struct SecondIn {
    @location(9) uv: vec2f,
    @location(10) color: vec4f,
    @location(11) fog: f32,
}

// The extra outputs' data of a vertex (ZrGpuSurface): its drawing position in the frame before
// and the perspective term there, q, which is 0 or less when it has none, its position in the
// world, its normal there with where that came from in w, its color before light (128 is 1.0 in
// 0 to 255 as the vertex colors) and the identity of its object.
struct SurfaceIn {
    @location(4) previous: vec3f,
    @location(5) world: vec3f,
    @location(6) normal: vec4f,
    @location(7) base: vec4f,
    @location(8) id: vec2u,
}

// VertexOut with the frame before's position in target pixels, as x w, y w and w with w = 1 / q,
// so that it is interpolated with the perspective of the frame before. Lane w is 1 where the
// vertex has a position of the frame before and 0 where it has none. The world position and the
// normal are interpolated with the perspective, the color before light in screen space as the
// color, the identity not at all.
struct VertexOutputs {
    @invariant @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) @interpolate(linear) color: vec4f,
    @location(2) @interpolate(linear) fog: f32,
    @location(3) previous: vec4f,
    @location(4) world: vec3f,
    @location(5) normal: vec4f,
    @location(6) @interpolate(linear) base: vec4f,
    @location(7) @interpolate(flat) id: vec2u,
    @location(8) uv2: vec2f,
    @location(9) @interpolate(linear) color2: vec4f,
    @location(10) @interpolate(linear) fog2: f32,
    @location(11) @interpolate(linear) q: f32,
}

fn place_position(position: vec4f) -> vec4f {
    if (position.w == 0.0) {
        // Direct homogeneous clip-space coordinates for a vertex straddling w = 0 (zero dead-zone).
        return vec4f(
            position.x * draw.target_space.z / draw.target_space.x * 2.0,
            -(position.y * draw.target_space.w / draw.target_space.y * 2.0),
            position.z / 16777216.0,
            0.0,
        );
    }
    // The drawing space's point x lands on target pixel x * scale: a target pixel k samples the
    // drawing space at k / scale, so at one pixel per unit the samples lie on whole units as the
    // original's did, and a larger target samples between them.
    let px = position.x * draw.target_space.z + 0.5;
    let py = position.y * draw.target_space.w + 0.5;
    let ndc = vec2f(px / draw.target_space.x * 2.0 - 1.0, 1.0 - py / draw.target_space.y * 2.0);
    // Dividing by a power of two keeps every 24-bit depth value exact.
    let depth = position.z / 16777216.0;
    let w = 1.0 / position.w;
    return vec4f(ndc * w, depth * w, w);
}

fn place(in: VertexIn) -> VertexOut {
    var out: VertexOut;
    out.position = place_position(in.position);
    out.uv = in.uv;
    out.color = in.color;
    out.fog = in.fog;
    out.uv2 = vec2f(0.0);
    out.color2 = vec4f(0.0);
    out.fog2 = 0.0;
    out.q = in.position.w;
    return out;
}

@vertex
fn vs_depth(@location(0) position: vec4f) -> @invariant @builtin(position) vec4f {
    return place_position(position);
}

@vertex
fn vs_main(in: VertexIn) -> VertexOut {
    return place(in);
}

@vertex
fn vs_second(in: VertexIn, second: SecondIn) -> VertexOut {
    var out = place(in);
    out.uv2 = second.uv;
    out.color2 = second.color;
    out.fog2 = second.fog;
    return out;
}

@vertex
fn vs_outputs(in: VertexIn, surface: SurfaceIn) -> VertexOutputs {
    return outputs_of(place(in), surface);
}

@vertex
fn vs_outputs_second(in: VertexIn, surface: SurfaceIn, second: SecondIn) -> VertexOutputs {
    var placed = place(in);
    placed.uv2 = second.uv;
    placed.color2 = second.color;
    placed.fog2 = second.fog;
    return outputs_of(placed, surface);
}

// VertexOutputs of a placed vertex and its ZrGpuSurface.
fn outputs_of(placed: VertexOut, surface: SurfaceIn) -> VertexOutputs {
    var out: VertexOutputs;
    out.position = placed.position;
    out.uv = placed.uv;
    out.color = placed.color;
    out.fog = placed.fog;
    out.uv2 = placed.uv2;
    out.color2 = placed.color2;
    out.fog2 = placed.fog2;
    out.q = placed.q;
    out.previous = vec4f(0.0);
    if (surface.previous.z > 0.0) {
        let w = 1.0 / surface.previous.z;
        let px = surface.previous.x * draw.target_space.z + 0.5;
        let py = surface.previous.y * draw.target_space.w + 0.5;
        out.previous = vec4f(px * w, py * w, w, 1.0);
    }
    out.world = surface.world;
    out.normal = surface.normal;
    out.base = surface.base;
    out.id = surface.id;
    return out;
}

// The motion of a pixel: where its surface was in the frame before, less where it is, in target
// pixels. 0 where a vertex of the triangle has no position of the frame before.
fn motion_of(in: VertexOutputs) -> vec2f {
    if (in.previous.w < 0.999 || in.previous.z <= 0.0) {
        return vec2f(0.0);
    }
    return in.previous.xy / in.previous.z - in.position.xy;
}

// The surface's normal in the world, packed for RGB10A2Unorm: the unit normal mapped to 0..1
// (n * 0.5 + 0.5) in xyz, and its source in the 2-bit alpha (1.0 the surface's own, 2/3 a table's,
// 1/3 the plane of the triangle from the world position's change down and across the target, 0 for
// no surface).
fn normal_of(in: VertexOutputs, facing: vec3f) -> vec4f {
    if (in.normal.w >= 0.25) {
        let square = dot(in.normal.xyz, in.normal.xyz);
        if (square > 1e-12) {
            let n = in.normal.xyz * inverseSqrt(square);
            return vec4f(clamp(n * 0.5 + 0.5, vec3f(0.0), vec3f(1.0)), select(2.0 / 3.0, 1.0, in.normal.w >= 0.75));
        }
    }
    let square = dot(facing, facing);
    if (square > 0.0 && square < 3.0e38) {
        let n = facing * inverseSqrt(square);
        return vec4f(clamp(n * 0.5 + 0.5, vec3f(0.0), vec3f(1.0)), 1.0 / 3.0);
    }
    return vec4f(0.0);
}

// Unit world normal from the surface's vertices or triangle plane (zero when neither is valid).
fn surface_world_normal(in: VertexOutputs, facing: vec3f) -> vec3f {
    if (in.normal.w >= 0.25) {
        let square = dot(in.normal.xyz, in.normal.xyz);
        if (square > 1e-12) {
            return in.normal.xyz * inverseSqrt(square);
        }
    }
    let square = dot(facing, facing);
    if (square > 0.0 && square < 3.0e38) {
        return facing * inverseSqrt(square);
    }
    return vec3f(0.0);
}

// Packs a perturbed world normal into RGB10A2Unorm keeping the original normal source tag.
fn normal_of_perturbed(in: VertexOutputs, perturbed: vec3f, facing: vec3f) -> vec4f {
    let base = normal_of(in, facing);
    if (base.w <= 0.0) {
        return base;
    }
    let sq = dot(perturbed, perturbed);
    if (!(sq > 1e-12)) {
        return base;
    }
    let n = perturbed * inverseSqrt(sq);
    return vec4f(clamp(n * 0.5 + 0.5, vec3f(0.0), vec3f(1.0)), base.w);
}

// Screen-space cotangent frame (T along +U, B along +V, N = n) from world and UV derivatives
// (no vertex tangents required). Columns 0 and 1 are zero when derivatives are degenerate.
fn cotangent_frame(n: vec3f, dpdx_w: vec3f, dpdy_w: vec3f, duv_dx: vec2f, duv_dy: vec2f) -> mat3x3f {
    let dp2perp = cross(n, dpdy_w);
    let dp1perp = cross(dpdx_w, n);
    let t = dp2perp * duv_dx.x + dp1perp * duv_dy.x;
    let b = dp2perp * duv_dx.y + dp1perp * duv_dy.y;
    let max_len2 = max(dot(t, t), dot(b, b));
    if (!(max_len2 > 1e-12) || max_len2 > 1e30) {
        return mat3x3f(vec3f(0.0), vec3f(0.0), n);
    }
    let invmax = inverseSqrt(max_len2);
    return mat3x3f(t * invmax, b * invmax, n);
}

// Approximate unit view direction from surface toward camera using screen-space world and depth
// derivatives (used for POM on unlit painted scenery that carries no camera uniform).
fn approx_view_dir(dpdx_w: vec3f, dpdy_w: vec3f, dz_dx: f32, dz_dy: f32, n: vec3f) -> vec3f {
    let lx2 = dot(dpdx_w, dpdx_w);
    if (!(lx2 > 1e-12) || lx2 > 1e30) {
        return n;
    }
    let e1 = dpdx_w * inverseSqrt(lx2);
    let ortho = dpdy_w - e1 * dot(dpdy_w, e1);
    let ly2 = dot(ortho, ortho);
    if (!(ly2 > 1e-12) || ly2 > 1e30) {
        return n;
    }
    let e2 = ortho * inverseSqrt(ly2);
    let vx = clamp(-dz_dx * inverseSqrt(lx2), -0.95, 0.95);
    let vy = clamp((-dz_dy - dot(dpdy_w, e1) * vx) * inverseSqrt(ly2), -0.95, 0.95);
    let vz = sqrt(max(1.0 - clamp(vx * vx + vy * vy, 0.0, 0.96), 0.04));
    let raw = e1 * vx + e2 * vy + n * vz;
    let sq = dot(raw, raw);
    return select(n, raw * inverseSqrt(sq), sq > 1e-12);
}

// Compact 6-step Parallax Occlusion Mapping with linear crossing refinement and distance fade.
fn pom_uv(uv: vec2f, view_dir: vec3f, tbn: mat3x3f, duv_dx: vec2f, duv_dy: vec2f) -> vec2f {
    let t_sq = dot(tbn[0], tbn[0]);
    let b_sq = dot(tbn[1], tbn[1]);
    if (t_sq <= 1e-6 || b_sq <= 1e-6) {
        return uv;
    }
    let uv_rate = max(length(duv_dx), length(duv_dy));
    let dist_fade = 1.0 - smoothstep(0.015, 0.06, uv_rate);
    let height_scale = 0.035 * dist_fade;
    if (height_scale <= 1e-5) {
        return uv;
    }
    let vn = max(dot(view_dir, tbn[2]), 0.25);
    let p = vec2f(dot(view_dir, tbn[0]), dot(view_dir, tbn[1])) * (height_scale / vn);
    let step_uv = p / 6.0;
    let layer_step = 1.0 / 6.0;
    var cur_uv = uv;
    var cur_depth = 0.0;
    var cur_h = 1.0 - textureSampleGrad(pbr_rmh_tex, samp, cur_uv, duv_dx, duv_dy).b;
    var prev_uv = cur_uv;
    var prev_depth = cur_depth;
    var prev_h = cur_h;
    for (var s = 0; s < 6; s = s + 1) {
        if (cur_depth >= cur_h) {
            break;
        }
        prev_uv = cur_uv;
        prev_depth = cur_depth;
        prev_h = cur_h;
        cur_uv = cur_uv - step_uv;
        cur_depth = cur_depth + layer_step;
        cur_h = 1.0 - textureSampleGrad(pbr_rmh_tex, samp, cur_uv, duv_dx, duv_dy).b;
    }
    let after = cur_h - cur_depth;
    let before = prev_h - prev_depth;
    let denom = before - after;
    let w = select(0.0, clamp(before / denom, 0.0, 1.0), abs(denom) > 1e-5);
    return mix(prev_uv, cur_uv, w);
}

// Perturbs a unit world normal using an authored tangent-space normal map (_n, OpenGL
// convention: +R = +U, +G = -V up, +B = +N) when one is bound.
fn perturb_world_normal(base_n: vec3f, tbn: mat3x3f, uv: vec2f, duv_dx: vec2f, duv_dy: vec2f) -> vec3f {
    let base_sq = dot(base_n, base_n);
    if (!(base_sq > 1e-12)) {
        return base_n;
    }
    if ((draw_flags_w() & DRAW_FLAG_HAS_NORMAL_MAP) != 0u && draw_textured() != 0u) {
        let sample_n = textureSampleGrad(normal_tex, samp, uv, duv_dx, duv_dy);
        var tn_raw = sample_n.xyz * 2.0 - 1.0;
        if ((draw_flags_w() & DRAW_FLAG_NORMAL_MAP_RG) != 0u) {
            let xy = sample_n.xy * 2.0 - 1.0;
            tn_raw = vec3f(xy, sqrt(max(1.0 - dot(xy, xy), 0.0)));
        }
        let tn_sq = dot(tn_raw, tn_raw);
        if (tn_sq > 1e-4 && (dot(tbn[0], tbn[0]) > 1e-6 || dot(tbn[1], tbn[1]) > 1e-6)) {
            let tn = tn_raw * inverseSqrt(tn_sq);
            let mapped = tbn[0] * tn.x - tbn[1] * tn.y + base_n * max(tn.z, 0.05);
            let m_sq = dot(mapped, mapped);
            if (m_sq > 1e-12) {
                return mapped * inverseSqrt(m_sq);
            }
        }
        return base_n;
    }
    return base_n;
}

// The level of a texture with smaller levels that the original's rasteriser took for a pixel whose
// perspective term is q (draw.levels, zr_gpu_texture_level): k + log2(1 / q') * scale with q' = q times
// the view's factor, for the nearest level rounded, clamped to the levels the texture has.
fn texture_level(q: f32) -> f32 {
    var level = draw.levels.x;
    if (draw.levels.y != 0.0) {
        level = level - log2(abs(q * draw.levels.w)) * draw.levels.y;
    }
    if (draw.levels.z < 0.0) {
        level = floor(level + 0.5);
    }
    return clamp(level, 0.0, abs(draw.levels.z));
}

// The card's level of a pixel whose texture coordinates change by dx and dy to the next pixels: log2
// of the longer side of its footprint in texels of level 0.
fn card_level(dx: vec2f, dy: vec2f) -> f32 {
    let size = vec2f(textureDimensions(tex, 0));
    let rate = max(length(dx * size), length(dy * size));
    return log2(max(rate, 1e-12));
}

// The level a draw with the card's level samples at the card's level c (ZR_GPU_LEVELS_CARD): below
// the start s none (level 0 as without levels, returned as -1), above min(c, 2 (c - s)) plus the bias.
fn card_level_used(c: f32) -> f32 {
    if (c < draw.levels.y) {
        return -1.0;
    }
    return min(c, 2.0 * (c - draw.levels.y)) + draw.levels.x;
}

// The texel of a draw with the card's level at uv: level 0 exactly as without levels where the texture
// is not drawn at less than half its size, else the card's sample with its blend between levels and
// its anisotropy, its derivatives scaled so that its level is card_level_used.
// Algebraically: r^2 = max(|dx*size|^2, |dy*size|^2), c = 0.5*log2(r^2);
// c < s <=> r^2 < exp2(2*s), and exp2(min(c, 2*(c - s)) + b - c) == min(exp2(b), sqrt(r^2)*exp2(b - 2*s)).
fn card_texel_grad(uv: vec2f, dx: vec2f, dy: vec2f) -> vec4f {
    let size = vec2f(textureDimensions(tex, 0));
    let sx = dx * size;
    let sy = dy * size;
    let r2 = max(dot(sx, sx), dot(sy, sy));
    let thresh = exp2(2.0 * draw.levels.y);
    if (r2 < thresh) {
        return textureSampleLevel(tex, samp, uv, 0.0);
    }
    let b_scale = exp2(draw.levels.x);
    let scale = min(b_scale, sqrt(r2) * (b_scale / thresh));
    return textureSampleGrad(tex, samp, uv, dx * scale, dy * scale);
}

fn card_texel(uv: vec2f) -> vec4f {
    return card_texel_grad(uv, dpdx(uv), dpdy(uv));
}

// The texel of the draw's texture at uv: at the level of texture_level where the draw samples smaller
// levels, else at level 0 by the sampler alone.
fn sample_texel(uv: vec2f, q: f32) -> vec4f {
    if (draw.levels.z != 0.0) {
        return textureSampleLevel(tex, samp, uv, texture_level(q));
    }
    if (draw.levels.w < 0.0) {
        return card_texel(uv);
    }
    return textureSample(tex, samp, uv);
}

// sample_texel using precomputed UV derivatives (safe after POM offsets or inside branches).
fn sample_texel_grad(uv: vec2f, q: f32, dx: vec2f, dy: vec2f) -> vec4f {
    if (draw.levels.z != 0.0) {
        return textureSampleLevel(tex, samp, uv, texture_level(q));
    }
    if (draw.levels.w < 0.0) {
        return card_texel_grad(uv, dx, dy);
    }
    return textureSampleGrad(tex, samp, uv, dx, dy);
}

// Mitchell-Netravali cubic weight (B = 1/3, C = 1/3): balanced sharpness without ringing.
fn mitchell_weight(x_in: f32) -> f32 {
    let x = abs(x_in);
    let x2 = x * x;
    let x3 = x2 * x;
    if (x < 1.0) {
        return (7.0 * x3 - 12.0 * x2 + 16.0 / 3.0) / 6.0;
    }
    if (x < 2.0) {
        return ((-7.0 / 3.0) * x3 + 12.0 * x2 - 20.0 * x + 32.0 / 3.0) / 6.0;
    }
    return 0.0;
}

// Lanczos-3 sinc weight.
fn lanczos3_weight(x_in: f32) -> f32 {
    let x = abs(x_in);
    if (x < 1e-4) {
        return 1.0;
    }
    if (x >= 3.0) {
        return 0.0;
    }
    let px = 3.14159265 * x;
    return (sin(px) * sin(px / 3.0)) / (px * px / 3.0);
}

// 4x4 Mitchell-Netravali bicubic filter on level 0 of tex (RGB clamped to [0, 1], bilinear alpha).
fn sample_bicubic_texel(uv: vec2f) -> vec4f {
    let dims = vec2f(textureDimensions(tex, 0));
    let last = vec2i(dims) - vec2i(1);
    let p = uv * dims - vec2f(0.5);
    let base = vec2i(floor(p));
    let f = p - vec2f(base);
    let wx = array<f32, 4>(
        mitchell_weight(f.x + 1.0),
        mitchell_weight(f.x),
        mitchell_weight(f.x - 1.0),
        mitchell_weight(f.x - 2.0),
    );
    let wy = array<f32, 4>(
        mitchell_weight(f.y + 1.0),
        mitchell_weight(f.y),
        mitchell_weight(f.y - 1.0),
        mitchell_weight(f.y - 2.0),
    );
    var rgb_sum = vec3f(0.0);
    var w_sum = 0.0;
    var a00 = 0.0;
    var a10 = 0.0;
    var a01 = 0.0;
    var a11 = 0.0;
    for (var j = 0; j < 4; j = j + 1) {
        let py = clamp(base.y + j - 1, 0, last.y);
        let wyj = wy[j];
        var row_rgb = vec3f(0.0);
        var row_w = 0.0;
        for (var i = 0; i < 4; i = i + 1) {
            let px = clamp(base.x + i - 1, 0, last.x);
            let t = textureLoad(tex, vec2i(px, py), 0);
            let wxi = wx[i];
            row_rgb = row_rgb + t.rgb * wxi;
            row_w = row_w + wxi;
            if (j == 1 && i == 1) { a00 = t.a; }
            if (j == 1 && i == 2) { a10 = t.a; }
            if (j == 2 && i == 1) { a01 = t.a; }
            if (j == 2 && i == 2) { a11 = t.a; }
        }
        rgb_sum = rgb_sum + row_rgb * wyj;
        w_sum = w_sum + row_w * wyj;
    }
    let alpha = mix(mix(a00, a10, f.x), mix(a01, a11, f.x), f.y);
    return vec4f(clamp(rgb_sum / max(w_sum, 1e-6), vec3f(0.0), vec3f(1.0)), alpha);
}

// 6x6 Lanczos-3 filter on level 0 of tex with anti-ringing clamp to the central 2x2 neighbourhood.
fn sample_lanczos3_texel(uv: vec2f) -> vec4f {
    let dims = vec2f(textureDimensions(tex, 0));
    let last = vec2i(dims) - vec2i(1);
    let p = uv * dims - vec2f(0.5);
    let base = vec2i(floor(p));
    let f = p - vec2f(base);
    let wx = array<f32, 6>(
        lanczos3_weight(f.x + 2.0),
        lanczos3_weight(f.x + 1.0),
        lanczos3_weight(f.x),
        lanczos3_weight(f.x - 1.0),
        lanczos3_weight(f.x - 2.0),
        lanczos3_weight(f.x - 3.0),
    );
    let wy = array<f32, 6>(
        lanczos3_weight(f.y + 2.0),
        lanczos3_weight(f.y + 1.0),
        lanczos3_weight(f.y),
        lanczos3_weight(f.y - 1.0),
        lanczos3_weight(f.y - 2.0),
        lanczos3_weight(f.y - 3.0),
    );
    var rgb_sum = vec3f(0.0);
    var w_sum = 0.0;
    var lo = vec3f(1e9);
    var hi = vec3f(-1e9);
    var a00 = 0.0;
    var a10 = 0.0;
    var a01 = 0.0;
    var a11 = 0.0;
    for (var j = 0; j < 6; j = j + 1) {
        let py = clamp(base.y + j - 2, 0, last.y);
        let wyj = wy[j];
        var row_rgb = vec3f(0.0);
        var row_w = 0.0;
        for (var i = 0; i < 6; i = i + 1) {
            let px = clamp(base.x + i - 2, 0, last.x);
            let t = textureLoad(tex, vec2i(px, py), 0);
            let wxi = wx[i];
            row_rgb = row_rgb + t.rgb * wxi;
            row_w = row_w + wxi;
            if ((j == 2 || j == 3) && (i == 2 || i == 3)) {
                lo = min(lo, t.rgb);
                hi = max(hi, t.rgb);
                if (j == 2 && i == 2) { a00 = t.a; }
                if (j == 2 && i == 3) { a10 = t.a; }
                if (j == 3 && i == 2) { a01 = t.a; }
                if (j == 3 && i == 3) { a11 = t.a; }
            }
        }
        rgb_sum = rgb_sum + row_rgb * wyj;
        w_sum = w_sum + row_w * wyj;
    }
    let alpha = mix(mix(a00, a10, f.x), mix(a01, a11, f.x), f.y);
    return vec4f(clamp(rgb_sum / max(w_sum, 1e-6), lo, hi), alpha);
}

// The texel draw_color samples (skipped when the draw is untextured).
fn texel_of(uv: vec2f, q: f32) -> vec4f {
    if (draw_textured() == 0u) {
        return vec4f(1.0);
    }
    var uvc = uv;
    if (draw.bias.x != 0.0 || draw.bias.y != 0.0) {
        uvc = uv + draw.bias.xy / vec2f(textureDimensions(tex));
    }
    let sf = draw_sample_filter();
    if (sf == 1u) {
        return sample_bicubic_texel(uvc);
    }
    if (sf == 2u) {
        return sample_lanczos3_texel(uvc);
    }
    return sample_texel(uvc, q);
}

fn texel_of_grad(uv: vec2f, q: f32, dx: vec2f, dy: vec2f) -> vec4f {
    if (draw_textured() == 0u) {
        return vec4f(1.0);
    }
    var uvc = uv;
    if (draw.bias.x != 0.0 || draw.bias.y != 0.0) {
        uvc = uv + draw.bias.xy / vec2f(textureDimensions(tex));
    }
    let sf = draw_sample_filter();
    if (sf == 1u) {
        return sample_bicubic_texel(uvc);
    }
    if (sf == 2u) {
        return sample_lanczos3_texel(uvc);
    }
    return sample_texel_grad(uvc, q, dx, dy);
}

// The surface's color before light: the texture function of draw_color with the vertices' color
// before light in place of their color, without the alpha the highlight functions add, the fog
// and the factors of the blend. Alpha 1 says that a surface wrote it.
fn base_color_of(in: VertexOutputs, texel: vec4f) -> vec4f {
    return base_color_from(in.base.rgb * 255.0, texel);
}

// The base color output with its alpha telling what light the surface has and how much of it the
// fog leaves: from 0.8 to 1 for a surface lit by the scene's lights (characters, objects), from 0.3
// to 0.5 for one whose light is painted in its vertex colors (the places), from lane w of the
// vertices' color before light (ZrGpuSurface.base_color); the top of each range without fog, the
// bottom under fog alone.
fn surface_class(base: vec4f, in: VertexOutputs) -> vec4f {
    let kept = select(1.0, clamp(in.fog, 0.0, 1.0), draw_fog_on());
    return vec4f(base.rgb, select(0.3, 0.8, in.base.a > 0.5) + 0.2 * kept);
}

// base_color_of with the color before light given, cf on the scale 0 to 255.
fn base_color_from(cf: vec3f, texel: vec4f) -> vec4f {
    var rgb = cf;
    if (draw_textured() != 0u) {
        let ct = texel.rgb * 255.0;
        if (draw_tfx() == 1u) {
            rgb = ct;
        } else {
            rgb = min(ct * cf / 128.0, vec3f(255.0));
        }
    }
    return vec4f(rgb / 255.0, 1.0);
}

// The reflect output of a surface (ZR_GPU_OUTPUT_REFLECT, RG8Unorm): the share of its reflection
// strip, 255 for all of it (ZrGpuDrawParams.reflect), in red, and in green its class and packed
// roughness: 0.50 - 0.45 * roughness for painted scenery (0.50 in classic) and 1.00 - 0.45 *
// roughness for lit characters/objects (1.00 in classic).
fn reflect_of_roughness(in: VertexOutputs, roughness: f32) -> vec2f {
    let share = f32(draw.light.w & 255u) / 255.0;
    let base_g = select(0.50, 1.00, in.base.a > 0.5);
    return vec2f(share, base_g - 0.45 * clamp(roughness, 0.0, 1.0));
}

fn reflect_of(in: VertexOutputs) -> vec2f {
    return reflect_of_roughness(in, 0.0);
}

// Prepared surface sample for unlit/scenery extra-outputs passes: runs POM (when HAS_HEIGHT is
// set), samples diffuse and RMH maps, perturbs world normal (when _n is bound), and derives SSR
// roughness.
struct DrawSurface {
    uv: vec2f,
    texel: vec4f,
    n: vec3f,
    roughness: f32,
}

fn draw_prepare_surface(in: VertexOutputs, dpdx_w: vec3f, dpdy_w: vec3f, duv_dx: vec2f, duv_dy: vec2f,
                        dz_dx: f32, dz_dy: f32, facing: vec3f) -> DrawSurface {
    let fw = draw_flags_w();
    let tex_flag = draw_textured();
    let has_rmh = (fw & DRAW_FLAG_HAS_PBR_RMH) != 0u && tex_flag != 0u;
    let has_norm = (fw & DRAW_FLAG_HAS_NORMAL_MAP) != 0u && tex_flag != 0u;
    let pbr = (fw & DRAW_FLAG_PBR) != 0u;
    let base_n = surface_world_normal(in, facing);
    if (!has_rmh && !has_norm) {
        var roughness = 0.0;
        if (pbr) {
            let share = f32(draw.light.w & 255u) / 255.0;
            let base_r = select(0.85, 0.78, in.base.a > 0.5);
            roughness = clamp(mix(base_r, 0.15, clamp(share * 1.35, 0.0, 1.0)), 0.15, 0.92);
        }
        return DrawSurface(in.uv, texel_of(in.uv, in.position.w), base_n, roughness);
    }
    var uv = in.uv;
    var tbn = mat3x3f(vec3f(0.0), vec3f(0.0), base_n);
    if (dot(base_n, base_n) > 1e-12) {
        tbn = cotangent_frame(base_n, dpdx_w, dpdy_w, duv_dx, duv_dy);
    }
    var rmh = vec4f(1.0, 0.0, 1.0, 0.0);
    var rmh_flags = 0u;
    var texel: vec4f;
    if (has_rmh) {
        rmh = textureSampleGrad(pbr_rmh_tex, samp, uv, duv_dx, duv_dy);
        let u_rmh_flags = draw_rmh_flags();
        rmh_flags = select(u32(round(rmh.a * 255.0)), u_rmh_flags, u_rmh_flags != 0u);
        if ((rmh_flags & PBR_RMH_HAS_HEIGHT) != 0u && dot(base_n, base_n) > 1e-12) {
            let view_dir = approx_view_dir(dpdx_w, dpdy_w, dz_dx, dz_dy, base_n);
            uv = pom_uv(uv, view_dir, tbn, duv_dx, duv_dy);
            rmh = textureSampleGrad(pbr_rmh_tex, samp, uv, duv_dx, duv_dy);
        }
        texel = texel_of_grad(uv, in.position.w, duv_dx, duv_dy);
    } else {
        texel = texel_of(uv, in.position.w);
    }
    let n = select(base_n, perturb_world_normal(base_n, tbn, uv, duv_dx, duv_dy), has_norm);
    var roughness = 0.0;
    if (pbr) {
        let share = f32(draw.light.w & 255u) / 255.0;
        let base_r = select(0.85, 0.78, in.base.a > 0.5);
        roughness = clamp(mix(base_r, 0.15, clamp(share * 1.35, 0.0, 1.0)), 0.15, 0.92);
    }
    if ((rmh_flags & PBR_RMH_HAS_ROUGHNESS) != 0u) {
        roughness = clamp(rmh.r, 0.04, 1.0);
    }
    return DrawSurface(uv, texel, n, roughness);
}

fn alpha_passes(mode: u32, alpha: f32, reference: f32) -> bool {
    switch mode {
        case 0u: { return false; }
        case 1u: { return true; }
        case 2u: { return alpha < reference; }
        case 3u: { return alpha <= reference; }
        case 4u: { return alpha == reference; }
        case 5u: { return alpha >= reference; }
        case 6u: { return alpha > reference; }
        default: { return alpha != reference; }
    }
}

// A coefficient of blend_part: four bits from bit at, signed, in halves.
fn part_half(word: u32, at: u32) -> f32 {
    return f32(bitcast<i32>(word << (28u - at)) >> 28u) * 0.5;
}

// The part of the blend a draw makes, from draw.light.y. The console's blend (A - B) * C + D takes
// C above 1.0 and clamps only the result; the device draws the pixels whose C is above 1.0 in
// draws of their own (above_plan of zr_gpu.cpp).
//   bits 0 and 1: the pixels drawn: 0 all, 1 those whose C is at most 1.0, 2 those above
//   bit 2: C is FIX / 128 (in draw.fog_color.a), else the pixel's alpha / 128 in whole levels
//   bit 3: the color written is S = clamp(p Cs + q) with p = p1 C + p0 and q = q1 C + q0, the
//          coefficients in halves in bits 8, 12, 16 and 20 (with Cs and S from 0 to 1)
//   bit 4: the alpha written is C - 1, a factor for the target, instead of the pixel's alpha
// Applies the blend_part linear transform and alpha output for a pixel that already passed the
// factor discard in prepare_layered.
fn blend_part_keep(rgb: vec3f, alpha: f32, alpha_whole: f32, shade: vec3f) -> vec4f {
    let part = draw.light.y;
    if ((part & 8u) == 0u) {
        return vec4f(rgb * shade / 255.0, min(alpha / 128.0, 1.0));
    }
    let factor = select(alpha_whole / 128.0, draw_fix(), (part & 4u) != 0u);
    let p = part_half(part, 8u) * factor + part_half(part, 12u);
    let q = part_half(part, 16u) * factor + part_half(part, 20u);
    let s = clamp(p * (rgb * shade / 255.0) + vec3f(q), vec3f(0.0), vec3f(1.0));
    return vec4f(s, select(min(alpha / 128.0, 1.0), factor - 1.0, (part & 16u) != 0u));
}

fn blend_part(rgb: vec3f, alpha: f32, alpha_whole: f32, shade: vec3f) -> vec4f {
    let part = draw.light.y;
    let factor = select(alpha_whole / 128.0, draw_fix(), (part & 4u) != 0u);
    if (DISCARDS && (part & 3u) != 0u && (factor > 1.0) != ((part & 3u) == 2u)) {
        discard;
    }
    return blend_part_keep(rgb, alpha, alpha_whole, shade);
}

// The color of a pixel: the texture function, the alpha test and its discards, the fog, the
// factors above 1.0 and the part of the blend, and the second layer over it.
fn draw_color(in: VertexOut) -> vec4f {
    return shaded_color(in, vec3f(1.0), vec3f(1.0));
}

// draw_color with the first layer's texel already sampled (fs_outputs reuses it for base_color).
fn draw_color_texel(in: VertexOut, texel: vec4f) -> vec4f {
    return finish_shaded(in, prepare_layered_texel(in, texel), vec3f(1.0), vec3f(1.0));
}

// What one layer of a draw gives a pixel before the blend: its color and alpha on the scale 0 to
// 255, the alpha in whole levels, and whether the alpha passes the test.
struct LayerColor {
    rgb: vec3f,
    alpha: f32,
    alpha_whole: f32,
    passes: bool,
}

// The texture function, the alpha test and the fog of a layer: cf and af the vertex color and alpha
// on the scale 0 to 255, ct and at the texel's (with at on the original's scale), textured whether
// the layer samples its texel, modes its texture function, texture alpha flag, alpha test and
// reference, fog the vertex's fog value toward fog_color where fog_on, whole the original's integer
// arithmetic (whole levels in, products rounded down).
fn layer_color(cf: vec3f, af_in: f32, ct_in: vec3f, at_in: f32, textured: bool, modes: vec4u, fog_on: bool,
               fog: f32, fog_color: vec3f, whole: bool, hdr: bool) -> LayerColor {
    var cv = cf;
    var af = af_in;
    var ct = ct_in;
    var at = at_in;
    if (whole) {
        cv = floor(cv + 0.5);
        af = floor(af + 0.5);
        ct = floor(ct + 0.5);
        at = floor(at + 0.5);
    }
    let unclamped = hdr && !whole;
    var rgb = cv;
    var alpha = af;
    if (textured) {
        let tcc = modes.y != 0u;
        switch modes.x {
            case 0u: { // modulate
                let m = ct * cv / 128.0;
                rgb = select(min(m, vec3f(255.0)), max(m, vec3f(0.0)), unclamped);
                if (tcc) { alpha = min(at * af / 128.0, 255.0); }
                if (whole) {
                    rgb = floor(rgb);
                    alpha = floor(alpha);
                }
            }
            case 1u: { // decal
                rgb = ct;
                if (tcc) { alpha = at; }
            }
            case 2u: { // highlight
                let h = ct * cv / 128.0 + vec3f(af);
                rgb = select(min(h, vec3f(255.0)), max(h, vec3f(0.0)), unclamped);
                if (tcc) { alpha = min(at + af, 255.0); }
            }
            default: { // highlight 2
                let h = ct * cv / 128.0 + vec3f(af);
                rgb = select(min(h, vec3f(255.0)), max(h, vec3f(0.0)), unclamped);
                if (tcc) { alpha = at; }
            }
        }
    }
    let alpha_whole = floor(alpha + 0.5);
    let passes = alpha_passes(modes.z, alpha_whole, f32(modes.w));
    if (fog_on) {
        rgb = mix(fog_color * 255.0, rgb, clamp(fog, 0.0, 1.0));
    }
    return LayerColor(rgb, alpha, alpha_whole, passes);
}

// A source color scaled by the blend's factor in the fragment stage (premultiply 1 by the alpha, 2
// by FIX), with factors above 1.0, before the target clamps them.
fn premultiplied(rgb_in: vec3f, alpha: f32, premultiply: u32, fix: f32, whole: bool, hdr: bool) -> vec3f {
    var rgb = rgb_in;
    let unclamped = hdr && !whole;
    if (premultiply == 1u) {
        let s = rgb * (alpha / 128.0);
        rgb = select(min(s, vec3f(255.0)), max(s, vec3f(0.0)), unclamped);
    } else if (premultiply == 2u) {
        let s = rgb * fix;
        rgb = select(min(s, vec3f(255.0)), max(s, vec3f(0.0)), unclamped);
    }
    if (whole && premultiply != 0u) {
        rgb = floor(rgb);
    }
    return rgb;
}

// Intermediate state of a surviving pixel after texture sampling, alpha test, factor discard and
// premultiply, before shade (shadow / post-occlusion AO) and the second layer are applied.
struct LayeredStage {
    rgb: vec3f,
    alpha: f32,
    alpha_whole: f32,
    texel2: vec4f,
}

// Early alpha-test and blend_part discard check using only the vertex alpha and pre-sampled
// texel, so lit fragments discarded by alpha test skip per-pixel lighting completely.
fn discard_check_early(in_alpha: f32, texel: vec4f) {
    if (!DISCARDS) {
        return;
    }
    let whole = (draw_flags_w() & 4u) != 0u;
    let tex_flag = draw_textured();
    var af = in_alpha * 255.0;
    var at = select(texel.a * 255.0, texel.a * 128.0, tex_flag == 2u);
    if (whole) {
        af = floor(af + 0.5);
        at = floor(at + 0.5);
    }
    var alpha = af;
    if (tex_flag != 0u && draw_tcc() != 0u) {
        switch draw_tfx() {
            case 0u: {
                alpha = min(at * af / 128.0, 255.0);
                if (whole) {
                    alpha = floor(alpha);
                }
            }
            case 1u: { alpha = at; }
            case 2u: { alpha = min(at + af, 255.0); }
            default: { alpha = at; }
        }
    }
    let alpha_whole = floor(alpha + 0.5);
    let passes = alpha_passes(draw_alpha_test(), alpha_whole, f32(draw_alpha_ref()));
    if (passes == draw_atest_invert()) {
        discard;
    }
    let part = draw.light.y;
    let factor = select(alpha_whole / 128.0, draw_fix(), (part & 4u) != 0u);
    if ((part & 3u) != 0u && (factor > 1.0) != ((part & 3u) == 2u)) {
        discard;
    }
}

// Runs the texture function, alpha test and blend_part factor discards, and premultiplies when
// applicable using an already-sampled first-layer texel. Post-discard work (shadows,
// occlusion_sample) runs only for pixels that survive this stage.
fn prepare_layered_texel(in: VertexOut, texel: vec4f) -> LayeredStage {
    var texel2 = vec4f(0.0);
    if (SECOND_LAYER && draw_second_textured() != 0u) {
        var uv2 = in.uv2;
        if (draw.bias.z != 0.0 || draw.bias.w != 0.0) {
            uv2 = uv2 + draw.bias.zw / vec2f(textureDimensions(tex2));
        }
        texel2 = textureSample(tex2, samp2, uv2);
    }
    // Vertex color and texel alpha as 0..255 values.
    let cf = in.color.rgb * 255.0;
    // A target stores the original's alpha 128 as 1.0, an image stores the byte itself.
    let tex_flag = draw_textured();
    let flags_w = draw_flags_w();
    let at = select(texel.a * 255.0, texel.a * 128.0, tex_flag == 2u);
    let whole = (flags_w & 4u) != 0u;
    let hdr = (flags_w & 8u) != 0u;
    var ct = texel.rgb * 255.0;
    let luma_packed = flags_w >> 8u;
    if (luma_packed != 0u && tex_flag != 0u) {
        let w = vec3f(f32(luma_packed & 255u), f32((luma_packed >> 8u) & 255u), f32((luma_packed >> 16u) & 255u));
        if (whole) {
            let terms = floor(floor(ct + 0.5) * w / 128.0);
            ct = vec3f(min(terms.r + terms.g + terms.b, 255.0));
        } else {
            ct = vec3f(min(dot(ct, w) / 128.0, 255.0));
        }
    }
    let modes = draw_modes();
    var layer = layer_color(cf, in.color.a * 255.0, ct, at, tex_flag != 0u, modes,
                            draw_fog_on(), in.fog, draw_fog_rgb(), whole, hdr);
    let alpha_aa = draw_alpha_aa();
    if (alpha_aa != 0u) {
        let fw = fwidth(layer.alpha);
        let threshold = select(max(f32(modes.w) - 0.5, 0.0), f32(modes.w) + 0.5, modes.z == 6u);
        if (fw > 1e-4) {
            if (alpha_aa == 2u) {
                if (threshold < 120.0) {
                    let hi = min(threshold + fw, 128.0);
                    if (hi > threshold + 1e-4) {
                        let cov = smoothstep(threshold, hi, layer.alpha);
                        layer.alpha = layer.alpha * mix(0.35, 1.0, cov);
                        layer.alpha_whole = floor(layer.alpha + 0.5);
                    }
                }
            } else if (threshold < 127.0) {
                let lo = max(threshold - 0.5 * fw, 0.0);
                let hi = min(threshold + 0.5 * fw, 128.0);
                if (hi > lo + 1e-4) {
                    let cov = smoothstep(lo, hi, layer.alpha);
                    layer.passes = cov > 0.0;
                    layer.alpha = layer.alpha * cov;
                    layer.alpha_whole = floor(layer.alpha + 0.5);
                }
            }
        }
    }
    if (DISCARDS && layer.passes == draw_atest_invert()) {
        discard;
    }
    let part = draw.light.y;
    let fix = draw_fix();
    let factor = select(layer.alpha_whole / 128.0, fix, (part & 4u) != 0u);
    if (DISCARDS && (part & 3u) != 0u && (factor > 1.0) != ((part & 3u) == 2u)) {
        discard;
    }
    var rgb = layer.rgb;
    if ((part & 8u) == 0u) {
        rgb = premultiplied(layer.rgb, layer.alpha, flags_w & 3u, fix, whole, hdr);
    }
    return LayeredStage(rgb, layer.alpha, layer.alpha_whole, texel2);
}

// Samples the layer textures, runs the texture function, alpha test and blend_part factor discards,
// and premultiplies when applicable. Post-discard work (shadows, occlusion_sample) runs only for
// pixels that survive this stage.
fn prepare_layered(in: VertexOut) -> LayeredStage {
    // With point sampling the original takes the texel that contains the coordinate, and its
    // coordinates have sixteenth-of-a-texel steps. Drawing one texel per pixel puts every sample
    // exactly on a texel border here, so a bias of a thirty-second of a texel settles the choice.
    // A target of another size than its drawing space has a bias per direction in space.zw
    // (zr_gpu_tie_bias) and none in target_size.w.
    return prepare_layered_texel(in, texel_of(in.uv, in.position.w));
}

// Applies shade/shade2, optional second layer and optional dither to a surviving pixel.
fn finish_shaded(in: VertexOut, stage: LayeredStage, shade: vec3f, shade2: vec3f) -> vec4f {
    var color = blend_part_keep(stage.rgb, stage.alpha, stage.alpha_whole, shade);
    if (SECOND_LAYER) {
        color = with_second(color, in, stage.texel2, shade2);
    }
    if (!DITHER) {
        return color;
    }
    return vec4f(color.rgb + vec3f((gradient_noise(in.position.xy) - 0.5) / 255.0), color.a);
}

// draw_color with the color multiplied by shade before the blend's factors take it (the shadow of
// a pixel lit here), and the second layer's by shade2.
fn shaded_color(in: VertexOut, shade: vec3f, shade2: vec3f) -> vec4f {
    return finish_shaded(in, prepare_layered(in), shade, shade2);
}

// The color of shaded_color before the dither.
fn layered_color(in: VertexOut, shade: vec3f, shade2: vec3f) -> vec4f {
    let stage = prepare_layered(in);
    let first = blend_part_keep(stage.rgb, stage.alpha, stage.alpha_whole, shade);
    if (!SECOND_LAYER) {
        return first;
    }
    return with_second(first, in, stage.texel2, shade2);
}

// The second layer over the first layer's color: the first as the target stores it, combined with
// the second layer's color by its blend mode (0: additive Cd + Cs * C, 1: normal (Cs - Cd) * As + Cd,
// 2: fixed (Cs - Cd) * FIX + Cd), clamped, which is what a second draw over the pixel the first
// draw wrote gives. Both are taken in whole levels by the card's rule, and the result is a whole
// level, which the target stores as it is.
fn with_second(first: vec4f, in: VertexOut, texel: vec4f, shade: vec3f) -> vec4f {
    let hdr = (draw_flags_w() & 8u) != 0u;
    let whole = draw_second_whole();
    let tex2_flag = draw_second_textured();
    let at2 = select(texel.a * 255.0, texel.a * 128.0, tex2_flag == 2u);
    let layer = layer_color(in.color2.rgb * 255.0, in.color2.a * 255.0, texel.rgb * 255.0, at2,
                            tex2_flag != 0u, draw_second_modes(), draw_second_fog_on(), in.fog2,
                            draw_second_fog_rgb(), whole, hdr);
    let blend_mode = draw_second_blend();
    let write_alpha = draw_second_write_alpha();
    let fix2 = draw_second_fix();
    if (hdr) {
        let base_rgb = max(first.rgb, vec3f(0.0));
        let base_a = clamp(first.a, 0.0, 1.0);
        if (!layer.passes) {
            return vec4f(base_rgb, base_a);
        }
        let src_a = min(layer.alpha / 128.0, 1.0);
        let alpha = select(base_a, src_a, write_alpha);
        if (blend_mode == 0u) {
            let rgb = premultiplied(layer.rgb, layer.alpha, draw_second_premultiply(), fix2, whole, true);
            let added = base_rgb + max(rgb * shade / 255.0, vec3f(0.0));
            return vec4f(added, alpha);
        }
        let src = max(layer.rgb * shade / 255.0, vec3f(0.0));
        var factor = fix2;
        if (blend_mode == 1u) {
            factor = select(src_a, layer.alpha_whole / 128.0, layer.alpha_whole > 128.0);
        }
        return vec4f(max(mix(base_rgb, src, factor), vec3f(0.0)), alpha);
    }
    let stored = stored_level(first);
    if (!layer.passes) {
        return stored / 255.0;
    }
    let src_a = min(layer.alpha / 128.0, 1.0);
    if (blend_mode == 0u) {
        let rgb = premultiplied(layer.rgb, layer.alpha, draw_second_premultiply(), fix2, whole, false);
        let source = stored_level(vec4f(rgb * shade / 255.0, src_a));
        let added = min(stored.rgb + source.rgb, vec3f(255.0));
        let alpha = select(stored.a, source.a, write_alpha);
        return vec4f(added, alpha) / 255.0;
    }
    let dst = stored.rgb / 255.0;
    let src = clamp(layer.rgb * shade / 255.0, vec3f(0.0), vec3f(1.0));
    var factor = fix2;
    if (blend_mode == 1u) {
        factor = select(src_a, layer.alpha_whole / 128.0, layer.alpha_whole > 128.0);
    }
    let blended = stored_level(vec4f(mix(dst, src, factor), src_a));
    let alpha = select(stored.a, blended.a, write_alpha);
    return vec4f(blended.rgb, alpha) / 255.0;
}

// The view distance of a stored depth (0 to 1 as D / 2^24): k / (D - c), 0 for none, matching
// view_distance of picture.wgsl.
fn occ_view_distance(stored: f32, k: f32, c: f32) -> f32 {
    let d = stored * 16777216.0 - c;
    if (abs(d) < 1e-3) {
        return 0.0;
    }
    let z = k / d;
    return select(0.0, z, z > 0.0);
}

// Soft-particle intersection fade: compares linearised view distances of the read-only scene depth
// buffer and the fragment, fading smoothly to 0 over soft_params.z world units near geometry seams.
// Returns 1.0 against cleared sky/background or invalid depth values.
fn soft_particle_fade(depth_tex: texture_2d<f32>, soft_params: vec4f, position: vec2f, stored_depth: f32) -> f32 {
    if (soft_params.z <= 0.0 || stored_depth <= 1e-6) {
        return 1.0;
    }
    let size = vec2i(textureDimensions(depth_tex)) - vec2i(1);
    let coord = clamp(vec2i(position), vec2i(0), size);
    let scene_stored = textureLoad(depth_tex, coord, 0).r;
    if (scene_stored <= 1e-6) {
        return 1.0;
    }
    let scene_z = occ_view_distance(scene_stored, soft_params.x, soft_params.y);
    let frag_z = occ_view_distance(stored_depth, soft_params.x, soft_params.y);
    if (scene_z <= 0.0 || frag_z <= 0.0) {
        return 1.0;
    }
    return smoothstep(0.0, soft_params.z, max(scene_z - frag_z, 0.0));
}

// The ambient occlusion factor at a translucent fragment's screen position and stored depth,
// matching occlusion_apply of picture.wgsl (2x2 depth-weighted bilateral lookup into the half-size
// AO factor and distance textures) with a smooth fade toward 1.0 when the fragment floats far in
// front of the opaque background.
fn occlusion_sample(occ_factor: texture_2d<f32>, occ_distance: texture_2d<f32>, occ_params: vec4f,
                    position: vec2f, stored_depth: f32) -> vec3f {
    if (occ_params.z <= 0.0) {
        return vec3f(1.0);
    }
    let z = occ_view_distance(stored_depth, occ_params.x, occ_params.y);
    if (z <= 0.0) {
        return vec3f(1.0);
    }
    let size = vec2i(textureDimensions(occ_factor)) - vec2i(1);
    let h = position / occ_params.z - 0.5;
    let base = vec2i(floor(h));
    let t = h - floor(h);
    let inv_sigma_log2 = 1.44269504 / max(0.02 * z, 0.02);
    var sum = vec3f(0.0);
    var weights = 0.0;
    var nearest = vec3f(1.0);
    var nearest_gap = 1e30;
    var any_valid = false;
    for (var i = 0; i < 4; i = i + 1) {
        let o = vec2i(i & 1, i >> 1);
        let c = clamp(base + o, vec2i(0), size);
        let d = textureLoad(occ_distance, c, 0).g;
        if (d <= 0.0) {
            continue;
        }
        any_valid = true;
        let f = textureLoad(occ_factor, c, 0).rgb;
        let bilinear = select(1.0 - t.x, t.x, o.x == 1) * select(1.0 - t.y, t.y, o.y == 1);
        let gap = abs(d - z);
        let w = (bilinear + 1e-3) * exp2(-gap * inv_sigma_log2);
        sum = sum + f * w;
        weights = weights + w;
        if (gap < nearest_gap) {
            nearest_gap = gap;
            nearest = f;
        }
    }
    if (!any_valid) {
        return vec3f(1.0);
    }
    let occ = select(nearest, sum / weights, weights > 1e-4);
    let fade_end = max(0.25 * z, 1.5);
    let fade = smoothstep(fade_end * 0.5, fade_end, nearest_gap);
    return mix(occ, vec3f(1.0), fade);
}

@fragment
fn fs_main(in: VertexOut) -> @location(0) vec4f {
    return draw_color(in);
}

// fs_main for the draws that ask for nothing but a texture times the vertex color: no test, no fog, no levels, no
// second layer, no factor above 1.0 (plain_fits of zr_gpu.cpp says which). The sheets of light of an attack lie over the
// whole picture several times, and a phone pays for every option that such a pixel only looks at. The arithmetic is
// that of layer_color, premultiplied and blend_part_keep, in their order.
@fragment
fn fs_plain(in: VertexOut) -> @location(0) vec4f {
    let texel = textureSample(tex, samp, in.uv);
    let hdr = (draw.packed0.y & 8u) != 0u;
    let at = select(texel.a * 255.0, texel.a * 128.0, draw_textured() == 2u);
    let m = (texel.rgb * 255.0) * (in.color.rgb * 255.0) / 128.0;
    let rgb = select(min(m, vec3f(255.0)), max(m, vec3f(0.0)), hdr);
    let af = in.color.a * 255.0;
    let alpha = select(af, min(at * af / 128.0, 255.0), draw_tcc() != 0u);
    let color = premultiplied(rgb, alpha, draw.packed0.y & 3u, draw_fix(), false, hdr);
    return vec4f(color / 255.0, min(alpha / 128.0, 1.0));
}
