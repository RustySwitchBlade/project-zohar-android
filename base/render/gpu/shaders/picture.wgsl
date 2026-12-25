// The picture's improvements beyond the original (zr_picture.cpp): ambient occlusion and the light of
// the glowing parts with their bloom. Each program is a section of this file, from the line that
// names it (four dashes, the word program and its name, in a comment) to the next such line, placed
// after the part before the first of them, which every program shares. The device draws each as an image pass (zr_gpu_image_pass): a full-screen triangle,
// the parameters at binding 0, a linear sampler at 1 and the inputs from binding 2 on.

struct Params {
    p: array<vec4f, 16>,
}
@group(0) @binding(0) var<uniform> u: Params;
@group(0) @binding(1) var linear_clamp: sampler;

struct ImageOut {
    @builtin(position) position: vec4f,
}

@vertex
fn vs_image(@builtin(vertex_index) index: u32) -> ImageOut {
    var out: ImageOut;
    let x = f32((index << 1u) & 2u);
    let y = f32(index & 2u);
    out.position = vec4f(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0);
    return out;
}

const PI: f32 = 3.14159265;

// Interleaved gradient noise (Jimenez 2014): 0 to 1, different from the neighbours' in every
// direction.
fn gradient_noise(p: vec2f) -> f32 {
    return fract(52.9829189 * fract(dot(floor(p), vec2f(0.06711056, 0.00583715))));
}

fn luma(c: vec3f) -> f32 {
    return dot(c, vec3f(0.299, 0.587, 0.114));
}

// The distance of a stored depth (0 to 1 as the depth texture holds D / 2^24) along the view: k / (D - c),
// 0 for none (the far plane or nearer than the camera).
fn view_distance(stored: f32, k: f32, c: f32) -> f32 {
    let d = stored * 16777216.0 - c;
    if (abs(d) < 1e-3) {
        return 0.0;
    }
    let z = k / d;
    return select(0.0, z, z > 0.0);
}

// The dead zone of the original glow's 8-bit steps: each of its copies was (C * alpha) >> 7 of
// 8-bit colours, which loses on average half a level and drops what falls under one. Smooth here,
// in levels of 255: nothing under a quarter of a level, the square of the excess up to one and a
// quarter, and three quarters of a level less above it.
fn dead_zone(c: vec3f) -> vec3f {
    let y = c * 255.0;
    let knee = (y - vec3f(0.25)) * (y - vec3f(0.25));
    let r = select(select(y - vec3f(0.75), knee * 0.5, y < vec3f(1.25)), vec3f(0.0), y < vec3f(0.25));
    return r / 255.0;
}

// A texture at uv through a cubic B-spline, from four bilinear taps (Sigg and Hadwiger 2005): smooth
// where a bilinear filter of a small level shows its texels as kinks.
fn bspline(t: texture_2d<f32>, uv: vec2f) -> vec3f {
    let size = vec2f(textureDimensions(t));
    let p = uv * size - 0.5;
    let i = floor(p);
    let f = p - i;
    let f2 = f * f;
    let f3 = f2 * f;
    let w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    let w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    let w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    let w3 = f3 / 6.0;
    let g0 = w0 + w1;
    let g1 = w2 + w3;
    let h0 = (i - 1.0 + w1 / g0 + 0.5) / size;
    let h1 = (i + 1.0 + w3 / g1 + 0.5) / size;
    let a = textureSampleLevel(t, linear_clamp, vec2f(h0.x, h0.y), 0.0).rgb;
    let b = textureSampleLevel(t, linear_clamp, vec2f(h1.x, h0.y), 0.0).rgb;
    let c = textureSampleLevel(t, linear_clamp, vec2f(h0.x, h1.y), 0.0).rgb;
    let d = textureSampleLevel(t, linear_clamp, vec2f(h1.x, h1.y), 0.0).rgb;
    return (a * g0.x + b * g1.x) * g0.y + (c * g0.x + d * g1.x) * g1.y;
}

// ---- program cs_occ_depth_pyramid
// Fused compute pass building occlusion depth levels 0, 1 and 2 in one dispatch: each 16 x 16
// workgroup computes 16 x 16 texels of level 0, reduces 2 x 2 in shared memory to 8 x 8 of level 1,
// and reduces 2 x 2 again to 4 x 4 of level 2 without round-tripping levels 0 or 1 through VRAM.
// p[0]: k, c of the view's depth, the target's size; p[1].x: d.
@group(0) @binding(2) var depth_full: texture_2d<f32>;
@group(0) @binding(3) var base_full: texture_2d<f32>;
@group(0) @binding(4) var out_l0: texture_storage_2d<rgba16float, write>;
@group(0) @binding(5) var out_l1: texture_storage_2d<rgba16float, write>;
@group(0) @binding(6) var out_l2: texture_storage_2d<rgba16float, write>;

var<workgroup> sh_occ_l0: array<vec4f, 256>;

fn cs_split_distance(found: vec2f) -> vec4f {
    if (found.x <= 0.0) {
        return vec4f(0.0, found.y, 0.0, 0.0);
    }
    let step = exp2(floor(log2(found.x)) - 8.0);
    let high = floor(found.x / step) * step;
    return vec4f(high, found.y, found.x - high, 0.0);
}

fn cs_occ_nearest(a: vec4f, b: vec4f) -> vec4f {
    if (b.x > 0.0 && (a.x == 0.0 || b.x + b.z < a.x + a.z)) {
        return b;
    }
    return a;
}

@compute @workgroup_size(16, 16, 1)
fn cs_occ_depth_pyramid(
    @builtin(workgroup_id) wid: vec3u,
    @builtin(local_invocation_id) lid: vec3u,
    @builtin(global_invocation_id) gid: vec3u,
) {
    let l0_dims = vec2i(textureDimensions(out_l0));
    let q = vec2i(gid.xy);
    var v = vec4f(0.0);
    if (q.x < l0_dims.x && q.y < l0_dims.y) {
        let size = vec2i(u.p[0].zw);
        let d = i32(u.p[1].x);
        var best = vec2f(0.0, 0.0);
        for (var i = 0; i < 4; i = i + 1) {
            let p = min(q * d + vec2i(i & 1, i >> 1) * (d - 1), size - vec2i(1));
            let kind = textureLoad(base_full, p, 0).a;
            if (kind < 0.25) {
                continue;
            }
            let z = view_distance(textureLoad(depth_full, p, 0).r, u.p[0].x, u.p[0].y);
            if (z > 0.0 && z <= 65000.0 && (best.x == 0.0 || z < best.x)) {
                best = vec2f(z, kind);
            }
        }
        v = cs_split_distance(best);
        textureStore(out_l0, q, v);
    }
    let idx = lid.y * 16u + lid.x;
    sh_occ_l0[idx] = v;
    workgroupBarrier();

    if ((lid.x & 1u) == 0u && (lid.y & 1u) == 0u) {
        var b1 = sh_occ_l0[idx];
        b1 = cs_occ_nearest(b1, sh_occ_l0[idx + 1u]);
        b1 = cs_occ_nearest(b1, sh_occ_l0[idx + 16u]);
        b1 = cs_occ_nearest(b1, sh_occ_l0[idx + 17u]);
        let l1_dims = vec2i(textureDimensions(out_l1));
        let q1 = vec2i(wid.xy * 8u + (lid.xy >> vec2u(1u)));
        if (q1.x < l1_dims.x && q1.y < l1_dims.y) {
            textureStore(out_l1, q1, b1);
        }
        sh_occ_l0[idx] = b1;
    }
    workgroupBarrier();

    if ((lid.x & 3u) == 0u && (lid.y & 3u) == 0u) {
        var b2 = sh_occ_l0[idx];
        b2 = cs_occ_nearest(b2, sh_occ_l0[idx + 2u]);
        b2 = cs_occ_nearest(b2, sh_occ_l0[idx + 32u]);
        b2 = cs_occ_nearest(b2, sh_occ_l0[idx + 34u]);
        let l2_dims = vec2i(textureDimensions(out_l2));
        let q2 = vec2i(wid.xy * 4u + (lid.xy >> vec2u(2u)));
        if (q2.x < l2_dims.x && q2.y < l2_dims.y) {
            textureStore(out_l2, q2, b2);
        }
    }
}

// ---- program cs_occ_main
// Compute version of occlusion_main: preloads an 18 x 18 shared-memory tile of level0 for normal
// reconstruction and local samples, hoists loop invariants, rejects coplanar/out-of-range taps
// before sqrt, computes back-face cosine algebraically, and packs (vis, z) into R32Uint.
@group(0) @binding(2) var level0: texture_2d<f32>;
@group(0) @binding(3) var level1: texture_2d<f32>;
@group(0) @binding(4) var level2: texture_2d<f32>;
@group(0) @binding(5) var out_raw: texture_storage_2d<rgba16float, write>;

var<workgroup> sh_l0_z: array<f32, 324>;
var<workgroup> sh_l0_k: array<f32, 324>;

fn cs_view_point(h: vec2f, z: f32) -> vec3f {
    let t = h * u.p[5].y;
    return vec3f((t.x - u.p[0].x) * u.p[0].z * z, -(t.y - u.p[0].y) * u.p[0].w * z, -z);
}

fn cs_level_texel(t: vec4f) -> vec2f {
    return vec2f(t.x + t.z, t.y);
}

fn cs_sectors(a: f32, b: f32) -> u32 {
    let first = u32(clamp(floor(a * 32.0 + 0.1), 0.0, 32.0));
    let last = u32(clamp(ceil(b * 32.0 - 0.1), 0.0, 32.0));
    if (last <= first) {
        return 0u;
    }
    let count = last - first;
    let bits = select((1u << count) - 1u, 0xFFFFFFFFu, count >= 32u);
    return bits << first;
}

struct CsSearch {
    h: vec2f,
    p: vec3f,
    v: vec3f,
    n: vec3f,
    n_angle: f32,
    sign_side: f32,
    texel_size: f32,
    size: vec2f,
    inv_k: f32,
    tile_origin: vec2i,
}

fn cs_level_sample(at: vec2f, len2: f32, tile_origin: vec2i) -> vec3f {
    if (len2 < 64.0) {
        let p = vec2i(at);
        let rel = p - tile_origin;
        if (rel.x >= 0 && rel.x < 18 && rel.y >= 0 && rel.y < 18) {
            let si = rel.y * 18 + rel.x;
            return vec3f(sh_l0_z[si], sh_l0_k[si], 1.0);
        }
        return vec3f(cs_level_texel(textureLoad(level0, p, 0)), 1.0);
    }
    if (len2 < 400.0) {
        return vec3f(cs_level_texel(textureLoad(level1, vec2i(at * 0.5), 0)), 2.0);
    }
    return vec3f(cs_level_texel(textureLoad(level2, vec2i(at * 0.25), 0)), 4.0);
}

fn cs_hidden(s: CsSearch, offset: vec2f, reach: f32, reach_lit: f32, fade_start: f32, thickness: f32) -> u32 {
    let at = s.h + offset;
    if (at.x < 0.0 || at.y < 0.0 || at.x >= s.size.x || at.y >= s.size.y) {
        return 0u;
    }
    let found = cs_level_sample(at, dot(offset, offset), s.tile_origin);
    if (found.x <= 0.0) {
        return 0u;
    }
    let delta = cs_view_point(at, found.x) - s.p;
    let depth_step = found.x * found.x * s.inv_k;
    let level_guard = found.z + 1.0 + select(0.0, found.z * 0.5 * sqrt(max(1.0 - s.n.z * s.n.z, 0.0)), found.z > 1.5);
    if (dot(delta, s.n) < found.x * s.texel_size * level_guard + 2.0 * depth_step) {
        return 0u;
    }
    let d2 = dot(delta, delta);
    let max_r = select(reach, reach_lit, found.y > 0.75);
    if (d2 < 1e-10 || d2 > max_r * max_r) {
        return 0u;
    }
    let inv_dist = inverseSqrt(d2);
    let att = 1.0 - smoothstep(max_r * fade_start, max_r, d2 * inv_dist);
    if (att <= 0.0) {
        return 0u;
    }
    let dot_dv = dot(delta, s.v);
    let front = acos(clamp(dot_dv * inv_dist, -1.0, 1.0));
    let bd = delta - s.v * thickness;
    let back = acos(clamp(dot(normalize(bd), s.v), -1.0, 1.0));
    let a = s.sign_side * front;
    let b = s.sign_side * back;
    let base_angle = s.n_angle - PI * 0.5;
    var low = clamp((min(a, b) - base_angle) / PI, 0.0625, 0.9375);
    var high = clamp((max(a, b) - base_angle) / PI, 0.0625, 0.9375);
    if (high <= low) {
        return 0u;
    }
    if (s.sign_side > 0.0) {
        low = mix(high, low, att);
    } else {
        high = mix(low, high, att);
    }
    return cs_sectors(low, high);
}

fn cs_l0_depth(c: vec2i, dims: vec2i, tile_origin: vec2i) -> f32 {
    if (c.x < 0 || c.y < 0 || c.x >= dims.x || c.y >= dims.y) {
        return 0.0;
    }
    let rel = c - tile_origin;
    if (rel.x >= 0 && rel.x < 18 && rel.y >= 0 && rel.y < 18) {
        return sh_l0_z[rel.y * 18 + rel.x];
    }
    return cs_level_texel(textureLoad(level0, c, 0)).x;
}

// Planar inverse-depth (1/z) slope along `axis` for normal reconstruction: 1/z is affine in screen
// coordinates on every flat 3D plane and quantized by a constant step inv_k, so testing wider
// central and one-sided baselines avoids 1-texel depth-staircase normal snapping on walls/floors.
fn cs_planar_inv_z_slope(q: vec2i, axis: vec2i, z: f32, zm1: f32, zp1: f32, dims: vec2i,
                         tile_origin: vec2i, inv_k: f32) -> f32 {
    let iz = 1.0 / z;
    let tol = max(2.2 * inv_k, 0.002 * iz);
    let zm4 = cs_l0_depth(q - axis * 4, dims, tile_origin);
    let zp4 = cs_l0_depth(q + axis * 4, dims, tile_origin);
    if (zm4 > 0.0 && zp4 > 0.0) {
        let izm4 = 1.0 / zm4;
        let izp4 = 1.0 / zp4;
        if (abs(0.5 * (izm4 + izp4) - iz) <= tol &&
            (zm1 <= 0.0 || abs(mix(iz, izm4, 0.25) - 1.0 / zm1) <= tol) &&
            (zp1 <= 0.0 || abs(mix(iz, izp4, 0.25) - 1.0 / zp1) <= tol)) {
            return (izp4 - izm4) * 0.125;
        }
    }
    let zm2 = cs_l0_depth(q - axis * 2, dims, tile_origin);
    let zp2 = cs_l0_depth(q + axis * 2, dims, tile_origin);
    if (zm2 > 0.0 && zp2 > 0.0) {
        let izm2 = 1.0 / zm2;
        let izp2 = 1.0 / zp2;
        if (abs(0.5 * (izm2 + izp2) - iz) <= tol &&
            (zm1 <= 0.0 || abs(0.5 * (iz + izm2) - 1.0 / zm1) <= tol) &&
            (zp1 <= 0.0 || abs(0.5 * (iz + izp2) - 1.0 / zp1) <= tol)) {
            return (izp2 - izm2) * 0.25;
        }
    }
    var best_err = tol + 1.0;
    var best_slope = 0.0;
    if (zm2 > 0.0 && zm4 > 0.0 && zm1 > 0.0) {
        let izm2 = 1.0 / zm2;
        let izm4 = 1.0 / zm4;
        let e1 = abs(0.5 * (iz + izm4) - izm2);
        let e2 = abs(0.5 * (iz + izm2) - 1.0 / zm1);
        let e = max(e1, e2);
        if (e <= tol) {
            best_err = e;
            best_slope = (iz - izm4) * 0.25;
        }
    }
    if (zp2 > 0.0 && zp4 > 0.0 && zp1 > 0.0) {
        let izp2 = 1.0 / zp2;
        let izp4 = 1.0 / zp4;
        let e1 = abs(0.5 * (iz + izp4) - izp2);
        let e2 = abs(0.5 * (iz + izp2) - 1.0 / zp1);
        let e = max(e1, e2);
        if (e <= tol && e < best_err) {
            best_err = e;
            best_slope = (izp4 - iz) * 0.25;
        }
    }
    if (best_err <= tol) {
        return best_slope;
    }
    if (zp1 <= 0.0 || (zm1 > 0.0 && abs(zm1 - z) < abs(zp1 - z))) {
        return iz - 1.0 / zm1;
    }
    return 1.0 / zp1 - iz;
}

fn cs_axis_tangent(h: vec2f, p: vec3f, axis: vec2f, z: f32, zm1: f32, zp1: f32, slope: f32) -> vec3f {
    let iz = 1.0 / z;
    let iz_p = iz + slope;
    if (iz_p > iz * 0.25) {
        return cs_view_point(h + axis, 1.0 / iz_p) - p;
    }
    let iz_m = iz - slope;
    if (iz_m > iz * 0.25) {
        return p - cs_view_point(h - axis, 1.0 / iz_m);
    }
    if (zp1 <= 0.0 || (zm1 > 0.0 && abs(zm1 - z) < abs(zp1 - z))) {
        return p - cs_view_point(h - axis, zm1);
    }
    return cs_view_point(h + axis, zp1) - p;
}

fn cs_screen_radius(radius: f32, z: f32, largest: f32) -> vec3f {
    var r = vec2f(radius / (u.p[0].z * z), radius / (u.p[0].w * z)) / u.p[5].y;
    var world = radius;
    let longest = max(r.x, r.y);
    if (longest > largest) {
        r = r * (largest / longest);
        world = world * (largest / longest);
    }
    return vec3f(r, world);
}

@compute @workgroup_size(16, 16, 1)
fn cs_occ_main(
    @builtin(workgroup_id) wid: vec3u,
    @builtin(local_invocation_id) lid: vec3u,
    @builtin(local_invocation_index) lidx: u32,
) {
    let dims = vec2i(textureDimensions(level0));
    let last = dims - vec2i(1);
    let tile_origin = vec2i(wid.xy * 16u) - vec2i(1);
    for (var i = lidx; i < 324u; i = i + 256u) {
        let sx = i32(i % 18u);
        let sy = i32(i / 18u);
        let t = cs_level_texel(textureLoad(level0, clamp(tile_origin + vec2i(sx, sy), vec2i(0), last), 0));
        sh_l0_z[i] = t.x;
        sh_l0_k[i] = t.y;
    }
    workgroupBarrier();

    let q = vec2i(wid.xy * 16u + lid.xy);
    if (q.x >= dims.x || q.y >= dims.y) {
        return;
    }
    let ci = (lid.y + 1u) * 18u + (lid.x + 1u);
    let z = sh_l0_z[ci];
    let kind = sh_l0_k[ci];
    let h = vec2f(q) + 0.5;
    if (z <= 0.0 || h.x < u.p[2].x || h.y < u.p[2].y || h.x > u.p[2].z || h.y > u.p[2].w) {
        textureStore(out_raw, q, vec4f(1.0, z, 0.0, 0.0));
        return;
    }
    let p = cs_view_point(h, z);
    let zl = select(0.0, sh_l0_z[ci - 1u], q.x > 0);
    let zr = select(0.0, sh_l0_z[ci + 1u], q.x < last.x);
    let zu = select(0.0, sh_l0_z[ci - 18u], q.y > 0);
    let zd = select(0.0, sh_l0_z[ci + 18u], q.y < last.y);
    if ((zl <= 0.0 && zr <= 0.0) || (zu <= 0.0 && zd <= 0.0)) {
        textureStore(out_raw, q, vec4f(1.0, z, 0.0, 0.0));
        return;
    }
    let inv_k = select(0.0, 1.0 / u.p[5].x, u.p[5].x > 0.0);
    let slope_x = cs_planar_inv_z_slope(q, vec2i(1, 0), z, zl, zr, dims, tile_origin, inv_k);
    let slope_y = cs_planar_inv_z_slope(q, vec2i(0, 1), z, zu, zd, dims, tile_origin, inv_k);
    let dx = cs_axis_tangent(h, p, vec2f(1.0, 0.0), z, zl, zr, slope_x);
    let dy = cs_axis_tangent(h, p, vec2f(0.0, 1.0), z, zu, zd, slope_y);
    let v = normalize(-p);
    let raw_n = cross(dy, dx);
    let n2 = dot(raw_n, raw_n);
    if (!(n2 > 1e-20)) {
        textureStore(out_raw, q, vec4f(1.0, z, 0.0, 0.0));
        return;
    }
    var n = raw_n * inverseSqrt(n2);
    if (dot(n, v) < 0.0) {
        n = -n;
    }
    let small = cs_screen_radius(u.p[1].x, z, u.p[1].z);
    let small_longest = max(small.x, small.y);
    if (small_longest < 1.0) {
        textureStore(out_raw, q, vec4f(1.0, z, 0.0, 0.0));
        return;
    }
    let large = cs_screen_radius(u.p[4].x, z, u.p[4].z);
    let large_longest = max(large.x, large.y);
    let large_steps = select(0u, u32(u.p[4].w), u.p[4].x > 0.0 && large_longest > small_longest * 1.25);
    let receiver_painted = kind < 0.75;
    let fade = select(smoothstep(1.0 / 12.0, 0.25, small.z / u.p[1].x), 1.0, receiver_painted);
    let small_lit = select(small.z, small.z * u.p[3].z, receiver_painted);
    let large_lit = 0.0;
    let inner = small_longest / max(large_longest, 1.0);
    let frame = u.p[1].w;
    let noise_slice = fract(gradient_noise(h) + frame * 0.61803399);
    let noise_step = fract(gradient_noise(h + vec2f(17.0, 23.0)) + frame * 0.75487767);
    let slices = u32(u.p[3].x);
    let steps = u32(u.p[3].y);
    let inv_steps = 1.0 / f32(steps);
    let inv_small_longest = 1.0 / small_longest;
    let inv_large_steps = select(0.0, 1.0 / f32(large_steps), large_steps > 0u);
    let small_thick = small.z * u.p[1].y;
    let large_thick = large.z * u.p[4].y;
    var s: CsSearch;
    s.h = h;
    s.p = p;
    s.v = v;
    s.n = n;
    s.texel_size = u.p[5].y * max(u.p[0].z, u.p[0].w);
    s.size = vec2f(dims);
    s.inv_k = inv_k;
    s.tile_origin = tile_origin;
    var visible_small = 0.0;
    var visible_large = 0.0;
    for (var slice = 0u; slice < slices; slice = slice + 1u) {
        let phi = (f32(slice) + noise_slice) * (PI / f32(slices));
        let omega = vec2f(cos(phi), sin(phi));
        let direction = vec3f(omega.x, -omega.y, 0.0);
        let ortho = direction - dot(direction, v) * v;
        let axis = normalize(cross(direction, v));
        let projected = n - axis * dot(n, axis);
        let length_projected = max(length(projected), 1e-4);
        s.n_angle = sign(dot(ortho, projected)) * acos(clamp(dot(projected, v) / length_projected, -1.0, 1.0));
        var mask = 0u;
        var mask_large = 0u;
        for (var side = 0u; side < 2u; side = side + 1u) {
            s.sign_side = select(-1.0, 1.0, side == 0u);
            let jitter = fract(noise_step + f32(side) * 0.5);
            for (var t = 0u; t < steps; t = t + 1u) {
                var f = (f32(t) + jitter) * inv_steps;
                f = max(f * f, inv_small_longest);
                mask = mask | cs_hidden(s, omega * small.xy * f * s.sign_side, small.z, small_lit, 0.6,
                                        small_thick);
            }
            if (large_steps > 0u) {
                for (var t = 0u; t < large_steps; t = t + 1u) {
                    let u_t = (f32(t) + jitter) * inv_large_steps;
                    let f = mix(inner, 1.0, u_t * sqrt(u_t));
                    mask_large = mask_large | cs_hidden(s, omega * large.xy * f * s.sign_side, large.z,
                                                        large_lit, 0.4, large_thick);
                }
            }
        }
        mask = mask & 0x3FFFFFFCu;
        mask_large = (mask_large | mask) & 0x3FFFFFFCu;
        visible_small = visible_small + (1.0 - f32(countOneBits(mask)) * (1.0 / 28.0));
        visible_large = visible_large + (1.0 - f32(countOneBits(mask_large)) * (1.0 / 28.0));
    }
    let visible = mix(visible_small, visible_large, select(0.0, u.p[3].w, large_steps > 0u)) / f32(slices);
    textureStore(out_raw, q, vec4f(mix(1.0, visible, fade), z, 0.0, 0.0));
}

// ---- program cs_occ_resolve
// Compute version of occlusion_resolve with an 18 x 18 shared-memory tile preload of raw occlusion
// and exp2 depth weighting, batched into the same compute pass as depth pyramid, main and factor.
// p[0]: history weight limit, 1 on cut, d; p[1..2]: projection now/before; p[3..8]: camera rows.
@group(0) @binding(2) var raw_tex: texture_2d<f32>;
@group(0) @binding(3) var half_depth: texture_2d<f32>;
@group(0) @binding(4) var history: texture_2d<f32>;
@group(0) @binding(5) var out_history: texture_storage_2d<rgba16float, write>;

var<workgroup> sh_raw: array<vec2f, 324>;

@compute @workgroup_size(16, 16, 1)
fn cs_occ_resolve(
    @builtin(workgroup_id) wid: vec3u,
    @builtin(local_invocation_id) lid: vec3u,
    @builtin(local_invocation_index) lidx: u32,
) {
    let dims = vec2i(textureDimensions(raw_tex));
    let last = dims - vec2i(1);
    let tile_origin = vec2i(wid.xy * 16u) - vec2i(1);
    for (var i = lidx; i < 324u; i = i + 256u) {
        let sx = i32(i % 18u);
        let sy = i32(i / 18u);
        sh_raw[i] = textureLoad(raw_tex, clamp(tile_origin + vec2i(sx, sy), vec2i(0), last), 0).rg;
    }
    workgroupBarrier();

    let q = vec2i(wid.xy * 16u + lid.xy);
    if (q.x >= dims.x || q.y >= dims.y) {
        return;
    }
    let level = textureLoad(half_depth, q, 0);
    let here = vec2f(level.x + level.z, level.y);
    if (here.x <= 0.0) {
        textureStore(out_history, q, vec4f(1.0, 0.0, 0.0, 0.0));
        return;
    }
    let z = here.x;
    var sum = 0.0;
    var sum2 = 0.0;
    var weights = 0.0;
    var low = 1.0;
    var high = 0.0;
    for (var dy = 0u; dy < 3u; dy = dy + 1u) {
        let row = (lid.y + dy) * 18u + lid.x;
        for (var dx = 0u; dx < 3u; dx = dx + 1u) {
            let s = sh_raw[row + dx];
            if (s.y <= 0.0) {
                continue;
            }
            let w = exp(-abs(s.y - z) / (0.03 * z)) * select(0.6, 1.0, dx == 1u && dy == 1u);
            sum = sum + s.x * w;
            sum2 = sum2 + s.x * s.x * w;
            weights = weights + w;
            if (w > 0.3) {
                low = min(low, s.x);
                high = max(high, s.x);
            }
        }
    }
    let now = select(1.0, sum / weights, weights > 0.0);
    low = min(low, now);
    high = max(high, now);
    let sigma = select(0.0, sqrt(max(sum2 / weights - now * now, 0.0)), weights > 0.0);
    var count = 1.0;
    var result = now;
    if (u.p[0].y < 0.5) {
        let full = (vec2f(q) + 0.5) * u.p[0].z;
        let c = vec4f((full.x - u.p[1].x) * u.p[1].z * z, -(full.y - u.p[1].y) * u.p[1].w * z, -z, 1.0);
        let w = vec4f(dot(u.p[3], c), dot(u.p[4], c), dot(u.p[5], c), 1.0);
        let b = vec3f(dot(u.p[6], w), dot(u.p[7], w), dot(u.p[8], w));
        let z_before = -b.z;
        let before = vec2f(b.x / (u.p[2].z * z_before) + u.p[2].x, -b.y / (u.p[2].w * z_before) + u.p[2].y) / u.p[0].z;
        let hsize = vec2f(dims);
        if (z_before > 0.0 && before.x >= 0.0 && before.y >= 0.0 && before.x < hsize.x && before.y < hsize.y) {
            let p_hist = before - vec2f(0.5);
            let base = vec2i(floor(p_hist));
            let frac = p_hist - vec2f(base);
            var h_vis = 0.0;
            var h_cnt = 0.0;
            var h_w = 0.0;
            for (var hy = 0; hy <= 1; hy = hy + 1) {
                for (var hx = 0; hx <= 1; hx = hx + 1) {
                    let hc = base + vec2i(hx, hy);
                    if (hc.x < 0 || hc.y < 0 || hc.x >= dims.x || hc.y >= dims.y) {
                        continue;
                    }
                    let tap = textureLoad(history, hc, 0);
                    if (tap.a > 0.0 && abs(tap.g - z_before) < 0.02 * z_before && abs(tap.b - here.y) < 0.25) {
                        let bw = select(1.0 - frac.x, frac.x, hx == 1) * select(1.0 - frac.y, frac.y, hy == 1);
                        h_vis = h_vis + tap.r * bw;
                        h_cnt = h_cnt + tap.a * bw;
                        h_w = h_w + bw;
                    }
                }
            }
            if (h_w > 0.25) {
                let old_vis = h_vis / h_w;
                let old_cnt = h_cnt / h_w;
                let max_cnt = mix(1.0, u.p[0].x, h_w);
                count = min(old_cnt + 1.0, max_cnt);
                let band = max(2.2 * sigma, 0.04);
                let c_low = max(low - 0.02, now - band);
                let c_high = min(high + 0.02, now + band);
                let held = clamp(old_vis, c_low, c_high);
                result = mix(held, now, 1.0 / count);
            }
        }
    }
    textureStore(out_history, q, vec4f(result, z, here.y, count));
}

// ---- program cs_occ_factor
// Compute version of occlusion_factor, batched into the same compute pass as cs_occ_resolve.
// p[0]: strength_map, strength_object, power_map, power_object; p[1].x: ZOHAR_PICTURE_VIEW.
@group(0) @binding(2) var resolved: texture_2d<f32>;
@group(0) @binding(3) var picture: texture_2d<f32>;
@group(0) @binding(4) var out_factor: texture_storage_2d<rgba16float, write>;

@compute @workgroup_size(16, 16, 1)
fn cs_occ_factor(@builtin(global_invocation_id) gid: vec3u) {
    let dims = vec2i(textureDimensions(resolved));
    let q = vec2i(gid.xy);
    if (q.x >= dims.x || q.y >= dims.y) {
        return;
    }
    let s = textureLoad(resolved, q, 0);
    let uv = (vec2f(q) + 0.5) / vec2f(dims);
    let color = clamp(textureSampleLevel(picture, linear_clamp, uv, 0.0).rgb, vec3f(0.0), vec3f(1.0));
    let bright = luma(color);
    if (u.p[1].x > 0.5) {
        let shown = select(select(fract(s.g / 10.0), s.b, u.p[1].x < 2.5), s.r, u.p[1].x < 1.5);
        textureStore(out_factor, q, vec4f(vec3f(shown), 1.0));
        return;
    }
    if (s.g <= 0.0) {
        textureStore(out_factor, q, vec4f(1.0, 1.0, 1.0, bright));
        return;
    }
    let painted = s.b < 0.75;
    let kept = clamp((s.b - select(0.8, 0.3, painted)) / (0.2 * 0.6), 0.0, 1.0);
    var strength = select(u.p[0].y, u.p[0].x, painted) * kept;
    if (painted) {
        strength = strength * mix(0.5, 1.0, smoothstep(0.02, 0.2, bright));
    }
    let a = pow(clamp(s.r, 0.0, 1.0), select(u.p[0].w, u.p[0].z, painted));
    let rho = color;
    let ca = 2.0404 * rho - 0.3324;
    let cb = -4.7951 * rho + 0.6417;
    let cc = 2.7552 * rho + 0.6903;
    let bounce = max(vec3f(a), ((ca * a + cb) * a + cc) * a);
    let factor_rgb = mix(vec3f(1.0), min(bounce, vec3f(1.0)), strength);
    textureStore(out_factor, q, vec4f(factor_rgb, bright));
}

// ---- program occlusion_depth
// The small depth of the occlusion: of each d x d pixels of the target (d: 2, more for a large picture;
// "half size" below stands for that size whatever d is), from four of them, the distance of the
// nearest surface and its class (the base color output's alpha: 0.8 to 1 lit, 0.3 to 0.5 painted,
// 0 none, the fog lowering each range). The distance is kept in two half floats, red and blue, the
// second what the first leaves of it: one half float holds a distance of 20 to a hundredth, which
// would make a far surface a stair that hides itself.
// p[0]: k, c of the view's depth, the target's size; p[1].x: d.
@group(0) @binding(2) var depth_full: texture_2d<f32>;
@group(0) @binding(3) var base_full: texture_2d<f32>;

// The distance in two parts that half floats hold: nine bits of it, which one holds exactly, and the
// rest. Rounding it to a half float here and taking the rest leaves the rounding to the card, which
// may do it again as it writes the texel, the other way where the distance lies between two half floats.
fn split_distance(found: vec2f) -> vec4f {
    if (found.x <= 0.0) {
        return vec4f(0.0, found.y, 0.0, 0.0);
    }
    let step = exp2(floor(log2(found.x)) - 8.0);
    let high = floor(found.x / step) * step;
    return vec4f(high, found.y, found.x - high, 0.0);
}

@fragment
fn occlusion_depth(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let size = vec2i(u.p[0].zw);
    let d = i32(u.p[1].x);
    var best = vec2f(0.0, 0.0);
    for (var i = 0; i < 4; i = i + 1) {
        let p = min(q * d + vec2i(i & 1, i >> 1) * (d - 1), size - vec2i(1));
        let kind = textureLoad(base_full, p, 0).a;
        if (kind < 0.25) {
            continue;
        }
        let z = view_distance(textureLoad(depth_full, p, 0).r, u.p[0].x, u.p[0].y);
        if (z > 0.0 && z <= 65000.0 && (best.x == 0.0 || z < best.x)) {
            best = vec2f(z, kind);
        }
    }
    return split_distance(best);
}

// ---- program occlusion_reduce
// A smaller level of the half-size depth: of each 2 x 2 texels the nearest surface.
@group(0) @binding(2) var depth_level: texture_2d<f32>;

@fragment
fn occlusion_reduce(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let size = vec2i(textureDimensions(depth_level));
    var best = vec4f(0.0);
    for (var i = 0; i < 4; i = i + 1) {
        let s = textureLoad(depth_level, min(q * 2 + vec2i(i & 1, i >> 1), size - vec2i(1)), 0);
        if (s.x > 0.0 && (best.x == 0.0 || s.x + s.z < best.x + best.z)) {
            best = s;
        }
    }
    return best;
}

// ---- program occlusion_main
// The occlusion at half size by visibility bitmasks (Therrien, Levesque, Gilet 2023): along a few
// directions across the screen, the samples within the radius mark the sectors of the half circle
// above the surface that they hide, each sample from its front to its back, a constant thickness
// behind it, and the share of open sectors is the visibility. Two scales: a small radius for the
// contacts and creases, and a large one for the shapes of the scene (corners of rooms, the ground
// under ledges and vehicles, walls meeting floors), whose samples reach the smaller levels of the
// depth. The large scale's sectors are added to the small one's, and its share of the result is the
// weight of the large scale.
// p[0]: x, y of the view's centre and the size of a pixel of the target at distance 1 along x and
//   y (the projection per axis, so that the footprint is round in the world at any shape).
// p[1]: the small radius in the world, the thickness as a share of it, the largest small radius in
//   half-size pixels, the frame's number for the noise.
// p[2]: the region of the view in half-size pixels (x0, y0, x1, y1).
// p[3]: slices, small steps on each side, the share of the small radius within which a character
//   darkens the place under it, the weight of the large scale.
// p[4]: the large radius in the world (0: none), the thickness as a share of it, the largest large
//   radius in half-size pixels, large steps on each side.
// p[5].x: k of the view's depth, as a magnitude: a step of the stored depth at distance z is z^2 / k
//   (0: none); p[5].y: d.
@group(0) @binding(2) var level0: texture_2d<f32>;
@group(0) @binding(3) var level1: texture_2d<f32>;
@group(0) @binding(4) var level2: texture_2d<f32>;

// The point of the view at a half-size position and distance: x right, y up, the camera looking
// along -z.
fn view_point(h: vec2f, z: f32) -> vec3f {
    let t = h * u.p[5].y;
    return vec3f((t.x - u.p[0].x) * u.p[0].z * z, -(t.y - u.p[0].y) * u.p[0].w * z, -z);
}

// The distance and class of a texel of a level: its two halves of the distance added.
fn level_texel(t: vec4f) -> vec2f {
    return vec2f(t.x + t.z, t.y);
}

// The depth and class at a half-size position, from the level the distance calls for, and the size
// of that level's texel in half-size pixels.
fn level_sample(h: vec2f, distance: f32) -> vec3f {
    if (distance < 8.0) {
        return vec3f(level_texel(textureLoad(level0, vec2i(h), 0)), 1.0);
    }
    if (distance < 20.0) {
        return vec3f(level_texel(textureLoad(level1, vec2i(h * 0.5), 0)), 2.0);
    }
    return vec3f(level_texel(textureLoad(level2, vec2i(h * 0.25), 0)), 4.0);
}

// The sectors from a to b (0 to 1 across the half circle) of 32. The ends are taken a tenth of a
// sector inward, so that a sample in the surface's own plane, whose angles the rounding leaves a
// hair inside the half circle, marks nothing.
fn sectors(a: f32, b: f32) -> u32 {
    let first = u32(clamp(floor(a * 32.0 + 0.1), 0.0, 32.0));
    let last = u32(clamp(ceil(b * 32.0 - 0.1), 0.0, 32.0));
    if (last <= first) {
        return 0u;
    }
    let count = last - first;
    let bits = select((1u << count) - 1u, 0xFFFFFFFFu, count >= 32u);
    return bits << first;
}

// The surface at a point of the search and what it is to hide: the view and normal of the point
// searched from, its angle in the slice and the side of the slice.
struct Search {
    h: vec2f,
    p: vec3f,
    v: vec3f,
    n: vec3f,
    n_angle: f32,
    sign_side: f32,
    texel_size: f32,
}

// The sectors that the surface at an offset in half-size pixels hides: none outside the picture,
// where nothing was drawn, on the surface's own plane, or farther than the reach in the world (for
// a character's surface, the reach of characters). Each is taken from its front to its back, the
// thickness behind it.
fn hidden(s: Search, offset: vec2f, reach: f32, reach_lit: f32, fade_start: f32, thickness: f32) -> u32 {
    let at = s.h + offset;
    let size = vec2f(textureDimensions(level0));
    if (at.x < 0.0 || at.y < 0.0 || at.x >= size.x || at.y >= size.y) {
        return 0u;
    }
    let found = level_sample(at, length(offset));
    if (found.x <= 0.0) {
        return 0u;
    }
    let delta = view_point(at, found.x) - s.p;
    let distance = length(delta);
    // Each level keeps the nearest of the pixels under its texel, which on a surface seen at a
    // grazing angle lies up to a texel's size above the surface's plane: a sample no higher than
    // that above the plane is the surface itself and hides nothing.
    // The stored depth steps by a distance that grows with its square: a surface far from the
    // camera, as under a long lens, is a stair of such steps, whose edges are no higher than a step
    // or two.
    let depth_step = select(0.0, found.x * found.x / u.p[5].x, u.p[5].x > 0.0);
    let level_guard = found.z + 1.0 + select(0.0, found.z * 0.5 * sqrt(max(1.0 - s.n.z * s.n.z, 0.0)), found.z > 1.5);
    if (dot(delta, s.n) < found.x * s.texel_size * level_guard + 2.0 * depth_step) {
        return 0u;
    }
    let max_r = select(reach, reach_lit, found.y > 0.75);
    if (distance < 1e-5 || distance > max_r) {
        return 0u;
    }
    let att = 1.0 - smoothstep(max_r * fade_start, max_r, distance);
    if (att <= 0.0) {
        return 0u;
    }
    let front = acos(clamp(dot(delta / distance, s.v), -1.0, 1.0));
    let back = acos(clamp(dot(normalize(delta - s.v * thickness), s.v), -1.0, 1.0));
    let a = s.sign_side * front;
    let b = s.sign_side * back;
    var low = clamp((min(a, b) - (s.n_angle - PI * 0.5)) / PI, 0.0625, 0.9375);
    var high = clamp((max(a, b) - (s.n_angle - PI * 0.5)) / PI, 0.0625, 0.9375);
    if (high <= low) {
        return 0u;
    }
    if (s.sign_side > 0.0) {
        low = mix(high, low, att);
    } else {
        high = mix(low, high, att);
    }
    return sectors(low, high);
}

// The radius on the screen along each axis for a radius in the world at distance z, in half-size
// pixels, held to the largest: the radii on the screen and in the world.
fn screen_radius(radius: f32, z: f32, largest: f32) -> vec3f {
    var r = vec2f(radius / (u.p[0].z * z), radius / (u.p[0].w * z)) / u.p[5].y;
    var world = radius;
    let longest = max(r.x, r.y);
    if (longest > largest) {
        r = r * (largest / longest);
        world = world * (largest / longest);
    }
    return vec3f(r, world);
}

fn l0_depth(c: vec2i, dims: vec2i) -> f32 {
    if (c.x < 0 || c.y < 0 || c.x >= dims.x || c.y >= dims.y) {
        return 0.0;
    }
    return level_texel(textureLoad(level0, c, 0)).x;
}

fn planar_inv_z_slope(q: vec2i, axis: vec2i, z: f32, zm1: f32, zp1: f32, dims: vec2i, inv_k: f32) -> f32 {
    let iz = 1.0 / z;
    let tol = max(2.2 * inv_k, 0.002 * iz);
    let zm4 = l0_depth(q - axis * 4, dims);
    let zp4 = l0_depth(q + axis * 4, dims);
    if (zm4 > 0.0 && zp4 > 0.0) {
        let izm4 = 1.0 / zm4;
        let izp4 = 1.0 / zp4;
        if (abs(0.5 * (izm4 + izp4) - iz) <= tol &&
            (zm1 <= 0.0 || abs(mix(iz, izm4, 0.25) - 1.0 / zm1) <= tol) &&
            (zp1 <= 0.0 || abs(mix(iz, izp4, 0.25) - 1.0 / zp1) <= tol)) {
            return (izp4 - izm4) * 0.125;
        }
    }
    let zm2 = l0_depth(q - axis * 2, dims);
    let zp2 = l0_depth(q + axis * 2, dims);
    if (zm2 > 0.0 && zp2 > 0.0) {
        let izm2 = 1.0 / zm2;
        let izp2 = 1.0 / zp2;
        if (abs(0.5 * (izm2 + izp2) - iz) <= tol &&
            (zm1 <= 0.0 || abs(0.5 * (iz + izm2) - 1.0 / zm1) <= tol) &&
            (zp1 <= 0.0 || abs(0.5 * (iz + izp2) - 1.0 / zp1) <= tol)) {
            return (izp2 - izm2) * 0.25;
        }
    }
    var best_err = tol + 1.0;
    var best_slope = 0.0;
    if (zm2 > 0.0 && zm4 > 0.0 && zm1 > 0.0) {
        let izm2 = 1.0 / zm2;
        let izm4 = 1.0 / zm4;
        let e1 = abs(0.5 * (iz + izm4) - izm2);
        let e2 = abs(0.5 * (iz + izm2) - 1.0 / zm1);
        let e = max(e1, e2);
        if (e <= tol) {
            best_err = e;
            best_slope = (iz - izm4) * 0.25;
        }
    }
    if (zp2 > 0.0 && zp4 > 0.0 && zp1 > 0.0) {
        let izp2 = 1.0 / zp2;
        let izp4 = 1.0 / zp4;
        let e1 = abs(0.5 * (iz + izp4) - izp2);
        let e2 = abs(0.5 * (iz + izp2) - 1.0 / zp1);
        let e = max(e1, e2);
        if (e <= tol && e < best_err) {
            best_err = e;
            best_slope = (izp4 - iz) * 0.25;
        }
    }
    if (best_err <= tol) {
        return best_slope;
    }
    if (zp1 <= 0.0 || (zm1 > 0.0 && abs(zm1 - z) < abs(zp1 - z))) {
        return iz - 1.0 / zm1;
    }
    return 1.0 / zp1 - iz;
}

fn axis_tangent(h: vec2f, p: vec3f, axis: vec2f, z: f32, zm1: f32, zp1: f32, slope: f32) -> vec3f {
    let iz = 1.0 / z;
    let iz_p = iz + slope;
    if (iz_p > iz * 0.25) {
        return view_point(h + axis, 1.0 / iz_p) - p;
    }
    let iz_m = iz - slope;
    if (iz_m > iz * 0.25) {
        return p - view_point(h - axis, 1.0 / iz_m);
    }
    if (zp1 <= 0.0 || (zm1 > 0.0 && abs(zm1 - z) < abs(zp1 - z))) {
        return p - view_point(h - axis, zm1);
    }
    return view_point(h + axis, zp1) - p;
}

@fragment
fn occlusion_main(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let here = level_texel(textureLoad(level0, q, 0));
    let h = vec2f(q) + 0.5;
    if (here.x <= 0.0 || h.x < u.p[2].x || h.y < u.p[2].y || h.x > u.p[2].z || h.y > u.p[2].w) {
        return vec4f(1.0, here.x, 0.0, 0.0);
    }
    let z = here.x;
    let p = view_point(h, z);
    // The plane of the surface from the depth around it using planar inverse-depth (1/z) slopes.
    let dims = vec2i(textureDimensions(level0));
    let size = dims - vec2i(1);
    let zl = select(0.0, level_texel(textureLoad(level0, max(q - vec2i(1, 0), vec2i(0)), 0)).x, q.x > 0);
    let zr = select(0.0, level_texel(textureLoad(level0, min(q + vec2i(1, 0), size), 0)).x, q.x < size.x);
    let zu = select(0.0, level_texel(textureLoad(level0, max(q - vec2i(0, 1), vec2i(0)), 0)).x, q.y > 0);
    let zd = select(0.0, level_texel(textureLoad(level0, min(q + vec2i(0, 1), size), 0)).x, q.y < size.y);
    if ((zl <= 0.0 && zr <= 0.0) || (zu <= 0.0 && zd <= 0.0)) {
        return vec4f(1.0, z, 0.0, 0.0);
    }
    let inv_k = select(0.0, 1.0 / u.p[5].x, u.p[5].x > 0.0);
    let slope_x = planar_inv_z_slope(q, vec2i(1, 0), z, zl, zr, dims, inv_k);
    let slope_y = planar_inv_z_slope(q, vec2i(0, 1), z, zu, zd, dims, inv_k);
    let dx = axis_tangent(h, p, vec2f(1.0, 0.0), z, zl, zr, slope_x);
    let dy = axis_tangent(h, p, vec2f(0.0, 1.0), z, zu, zd, slope_y);
    let v = normalize(-p);
    let raw_n = cross(dy, dx);
    let n2 = dot(raw_n, raw_n);
    if (!(n2 > 1e-20)) {
        return vec4f(1.0, z, 0.0, 0.0);
    }
    var n = raw_n * inverseSqrt(n2);
    if (dot(n, v) < 0.0) {
        n = -n;
    }
    // The two radii on the screen, each held to its largest.
    let small = screen_radius(u.p[1].x, z, u.p[1].z);
    let small_longest = max(small.x, small.y);
    if (small_longest < 1.0) {
        return vec4f(1.0, z, 0.0, 0.0);
    }
    let large = screen_radius(u.p[4].x, z, u.p[4].z);
    let large_longest = max(large.x, large.y);
    let large_steps = select(0u, u32(u.p[4].w), u.p[4].x > 0.0 && large_longest > small_longest * 1.25);
    let receiver_painted = here.y < 0.75;
    // On a character's surface, where the screen's limit shrinks the reach to a small part of the
    // radius in the world, as on a face close to the camera, the occlusion would find only the small
    // creases of the surface: it fades out from a quarter of the radius down to a twelfth (a
    // character's face from about 3 to 1 units away at the usual field of view). The places keep it.
    let fade = select(smoothstep(1.0 / 12.0, 0.25, small.z / u.p[1].x), 1.0, receiver_painted);
    // A character darkens the place under it only within its share of the small radius: its own
    // shadow does the rest. The large scale is the shapes of the places alone: characters and objects
    // hide nothing at it, so that a mech or a crowd does not darken itself or the ground as a whole.
    let small_lit = select(small.z, small.z * u.p[3].z, receiver_painted);
    let large_lit = 0.0;
    // The share of the large radius inside the small one, where the large scale's samples start.
    let inner = small_longest / max(large_longest, 1.0);
    let frame = u.p[1].w;
    let noise_slice = fract(gradient_noise(in.position.xy) + frame * 0.61803399);
    let noise_step = fract(gradient_noise(in.position.xy + vec2f(17.0, 23.0)) + frame * 0.75487767);
    let slices = u32(u.p[3].x);
    let steps = u32(u.p[3].y);
    var s: Search;
    s.h = h;
    s.p = p;
    s.v = v;
    s.n = n;
    s.texel_size = u.p[5].y * max(u.p[0].z, u.p[0].w);
    var visible_small = 0.0;
    var visible_large = 0.0;
    for (var slice = 0u; slice < slices; slice = slice + 1u) {
        let phi = (f32(slice) + noise_slice) * PI / f32(slices);
        let omega = vec2f(cos(phi), sin(phi));
        let direction = vec3f(omega.x, -omega.y, 0.0);
        let ortho = direction - dot(direction, v) * v;
        let axis = normalize(cross(direction, v));
        let projected = n - axis * dot(n, axis);
        let length_projected = max(length(projected), 1e-4);
        s.n_angle = sign(dot(ortho, projected)) * acos(clamp(dot(projected, v) / length_projected, -1.0, 1.0));
        var mask = 0u;
        var mask_large = 0u;
        for (var side = 0u; side < 2u; side = side + 1u) {
            s.sign_side = select(-1.0, 1.0, side == 0u);
            let jitter = fract(noise_step + f32(side) * 0.5);
            for (var t = 0u; t < steps; t = t + 1u) {
                var f = (f32(t) + jitter) / f32(steps);
                f = max(f * f, 1.0 / small_longest);
                mask = mask | hidden(s, omega * small.xy * f * s.sign_side, small.z, small_lit, 0.6,
                                     small.z * u.p[1].y);
            }
            for (var t = 0u; t < large_steps; t = t + 1u) {
                let f = mix(inner, 1.0, pow((f32(t) + jitter) / f32(large_steps), 1.5));
                mask_large = mask_large | hidden(s, omega * large.xy * f * s.sign_side, large.z,
                                                 large_lit, 0.4, large.z * u.p[4].y);
            }
        }
        // The two sectors at each end, within about 11 degrees of the surface's plane, are left open:
        // a flat surface seen at a grazing angle, whose depth steps by whole pixels, would otherwise
        // hide them from itself.
        mask = mask & 0x3FFFFFFCu;
        mask_large = (mask_large | mask) & 0x3FFFFFFCu;
        visible_small = visible_small + (1.0 - f32(countOneBits(mask)) / 28.0);
        visible_large = visible_large + (1.0 - f32(countOneBits(mask_large)) / 28.0);
    }
    let visible = mix(visible_small, visible_large, select(0.0, u.p[3].w, large_steps > 0u)) / f32(slices);
    return vec4f(mix(1.0, visible, fade), z, 0.0, 0.0);
}

// ---- program occlusion_resolve
// The occlusion of this picture filtered across its neighbours of a similar depth, and added to the
// history of the pictures before it, found where the camera of the picture before saw the same
// point of the world; the history is kept where its distance and class agree with this picture's,
// and held to the range of the neighbours. A surface that moved on its own finds no such history and
// starts again.
// p[0]: the history's weight limit, 1 when the history is dropped (a cut), d.
// p[1], p[2]: the centre and a pixel's size at distance 1 of the camera now and of the one before, in
//   pixels of the target.
// p[3] to p[5]: the rows of the matrix from the camera now to the world; p[6] to p[8]: the rows of the
//   matrix from the world to the camera before.
@group(0) @binding(2) var raw: texture_2d<f32>;
@group(0) @binding(3) var half_depth: texture_2d<f32>;
@group(0) @binding(4) var history: texture_2d<f32>;

@fragment
fn occlusion_resolve(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let level = textureLoad(half_depth, q, 0);
    let here = vec2f(level.x + level.z, level.y);
    if (here.x <= 0.0) {
        return vec4f(1.0, 0.0, 0.0, 0.0);
    }
    let z = here.x;
    let dims = vec2i(textureDimensions(raw));
    let size = dims - vec2i(1);
    var sum = 0.0;
    var sum2 = 0.0;
    var weights = 0.0;
    var low = 1.0;
    var high = 0.0;
    for (var y = -1; y <= 1; y = y + 1) {
        for (var x = -1; x <= 1; x = x + 1) {
            let s = textureLoad(raw, clamp(q + vec2i(x, y), vec2i(0), size), 0).rg;
            if (s.y <= 0.0) {
                continue;
            }
            let w = exp(-abs(s.y - z) / (0.03 * z)) * select(0.6, 1.0, x == 0 && y == 0);
            sum = sum + s.x * w;
            sum2 = sum2 + s.x * s.x * w;
            weights = weights + w;
            if (w > 0.3) {
                low = min(low, s.x);
                high = max(high, s.x);
            }
        }
    }
    let now = select(1.0, sum / weights, weights > 0.0);
    low = min(low, now);
    high = max(high, now);
    let sigma = select(0.0, sqrt(max(sum2 / weights - now * now, 0.0)), weights > 0.0);
    var count = 1.0;
    var result = now;
    if (u.p[0].y < 0.5) {
        // The point in the camera now, in the world, and in the camera before.
        let full = (vec2f(q) + 0.5) * u.p[0].z;
        let c = vec4f((full.x - u.p[1].x) * u.p[1].z * z, -(full.y - u.p[1].y) * u.p[1].w * z, -z, 1.0);
        let w = vec4f(dot(u.p[3], c), dot(u.p[4], c), dot(u.p[5], c), 1.0);
        let b = vec3f(dot(u.p[6], w), dot(u.p[7], w), dot(u.p[8], w));
        let z_before = -b.z;
        let before = vec2f(b.x / (u.p[2].z * z_before) + u.p[2].x, -b.y / (u.p[2].w * z_before) + u.p[2].y) / u.p[0].z;
        let hdims = vec2i(textureDimensions(history));
        let hsize = vec2f(hdims);
        if (z_before > 0.0 && before.x >= 0.0 && before.y >= 0.0 && before.x < hsize.x && before.y < hsize.y) {
            let p_hist = before - vec2f(0.5);
            let base = vec2i(floor(p_hist));
            let frac = p_hist - vec2f(base);
            var h_vis = 0.0;
            var h_cnt = 0.0;
            var h_w = 0.0;
            for (var hy = 0; hy <= 1; hy = hy + 1) {
                for (var hx = 0; hx <= 1; hx = hx + 1) {
                    let hc = base + vec2i(hx, hy);
                    if (hc.x < 0 || hc.y < 0 || hc.x >= hdims.x || hc.y >= hdims.y) {
                        continue;
                    }
                    let tap = textureLoad(history, hc, 0);
                    if (tap.a > 0.0 && abs(tap.g - z_before) < 0.02 * z_before && abs(tap.b - here.y) < 0.25) {
                        let bw = select(1.0 - frac.x, frac.x, hx == 1) * select(1.0 - frac.y, frac.y, hy == 1);
                        h_vis = h_vis + tap.r * bw;
                        h_cnt = h_cnt + tap.a * bw;
                        h_w = h_w + bw;
                    }
                }
            }
            if (h_w > 0.25) {
                let old_vis = h_vis / h_w;
                let old_cnt = h_cnt / h_w;
                let max_cnt = mix(1.0, u.p[0].x, h_w);
                count = min(old_cnt + 1.0, max_cnt);
                let band = max(2.2 * sigma, 0.04);
                let c_low = max(low - 0.02, now - band);
                let c_high = min(high + 0.02, now + band);
                let held = clamp(old_vis, c_low, c_high);
                result = mix(held, now, 1.0 / count);
            }
        }
    }
    return vec4f(result, z, here.y, count);
}

// ---- program occlusion_factor
// The factor that the picture is multiplied by, at half size: the visibility A raised and weakened
// by the strength of the surface's class, through the bounce of light off the surface itself
// (Jimenez et al. 2016, per channel with the picture's color as its albedo), and on the places held
// back to half where the painted color is nearly black. Alpha: the brightness of the picture there, for the
// dither of the last step.
// p[0]: the strength on the places, on characters and objects, the power on the places, on
//   characters and objects.
@group(0) @binding(2) var resolved: texture_2d<f32>;
@group(0) @binding(3) var picture: texture_2d<f32>;

@fragment
fn occlusion_factor(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let s = textureLoad(resolved, q, 0);
    let uv = (vec2f(q) + 0.5) / vec2f(textureDimensions(resolved));
    let color = clamp(textureSampleLevel(picture, linear_clamp, uv, 0.0).rgb, vec3f(0.0), vec3f(1.0));
    let bright = luma(color);
    // The debug views of ZOHAR_PICTURE_VIEW: the visibility, the class, the distance.
    if (u.p[1].x > 0.5) {
        let shown = select(select(fract(s.g / 10.0), s.b, u.p[1].x < 2.5), s.r, u.p[1].x < 1.5);
        return vec4f(vec3f(shown), 1.0);
    }
    if (s.g <= 0.0) {
        return vec4f(1.0, 1.0, 1.0, bright);
    }
    let painted = s.b < 0.75;
    // The share of the surface's own color that the fog left (the class's range, base color output):
    // the occlusion fades out under thick fog, so that fogged scenery keeps its veil, and holds its
    // strength under the light haze many places have at every distance.
    let kept = clamp((s.b - select(0.8, 0.3, painted)) / (0.2 * 0.6), 0.0, 1.0);
    var strength = select(u.p[0].y, u.p[0].x, painted) * kept;
    if (painted) {
        strength = strength * mix(0.5, 1.0, smoothstep(0.02, 0.2, bright));
    }
    let a = pow(clamp(s.r, 0.0, 1.0), select(u.p[0].w, u.p[0].z, painted));
    let rho = color;
    let ca = 2.0404 * rho - 0.3324;
    let cb = -4.7951 * rho + 0.6417;
    let cc = 2.7552 * rho + 0.6903;
    let bounce = max(vec3f(a), ((ca * a + cb) * a + cc) * a);
    let factor = mix(vec3f(1.0), min(bounce, vec3f(1.0)), strength);
    return vec4f(factor, bright);
}

// ---- program occlusion_apply
// The factor brought to the target's size, each pixel taking the half-size texels around it that lie
// at its own depth, multiplied into the picture by the blend. p[0]: k, c of the view's depth, the
// dither (1 on), d.
@group(0) @binding(2) var factor: texture_2d<f32>;
@group(0) @binding(3) var factor_depth: texture_2d<f32>;
@group(0) @binding(4) var target_depth: texture_2d<f32>;
@group(0) @binding(5) var target_base: texture_2d<f32>;

@fragment
fn occlusion_apply(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    if (textureLoad(target_base, p, 0).a < 0.25) {
        discard;
    }
    let size = vec2i(textureDimensions(factor)) - vec2i(1);
    let h = in.position.xy / u.p[0].w - 0.5;
    let base = vec2i(floor(h));
    var coords: array<vec2i, 4>;
    var factors: array<vec4f, 4>;
    var any_occluded = false;
    for (var i = 0; i < 4; i = i + 1) {
        let o = vec2i(i & 1, i >> 1);
        let c = clamp(base + o, vec2i(0), size);
        let f = textureLoad(factor, c, 0);
        coords[i] = c;
        factors[i] = f;
        any_occluded = any_occluded || any(f.rgb < vec3f(1.0));
    }
    if (!any_occluded) {
        discard;
    }
    let z = view_distance(textureLoad(target_depth, p, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        discard;
    }
    let t = h - vec2f(base);
    let inv_sigma = 1.44269504 / (0.02 * z);
    var sum = vec4f(0.0);
    var weights = 0.0;
    var nearest = vec4f(1.0);
    var nearest_gap = 1e30;
    for (var i = 0; i < 4; i = i + 1) {
        let o = vec2i(i & 1, i >> 1);
        let d = textureLoad(factor_depth, coords[i], 0).g;
        let f = factors[i];
        let bilinear = select(1.0 - t.x, t.x, o.x == 1) * select(1.0 - t.y, t.y, o.y == 1);
        let gap = abs(d - z);
        let w = (bilinear + 1e-3) * exp2(-gap * inv_sigma);
        sum = sum + f * w;
        weights = weights + w;
        if (gap < nearest_gap) {
            nearest_gap = gap;
            nearest = f;
        }
    }
    var f = select(nearest, sum / weights, weights > 1e-4);
    var rgb = f.rgb;
    if (all(rgb >= vec3f(1.0))) {
        discard;
    }
    if (u.p[0].z > 0.5) {
        // Noise of half a level of the result either way, as a share of the picture's brightness.
        let n = (gradient_noise(in.position.xy) - 0.5) / (255.0 * max(f.a, 0.02));
        rgb = clamp(rgb + vec3f(clamp(n, -0.05, 0.05)), vec3f(0.0), vec3f(1.0));
    }
    return vec4f(rgb, 1.0);
}

// ---- program glow_down
// A level of the glow: each texel the mean of the source over the texel's own area, from a grid of
// bilinear taps across it, times a factor. p[0]: the source's size, this level's size; p[1].x the
// factor; p[2]: normalized source window (x0, y0, x1, y1), outside which samples are black.
@group(0) @binding(2) var glow_source: texture_2d<f32>;

@fragment
fn glow_down(in: ImageOut) -> @location(0) vec4f {
    let ratio = u.p[0].xy / u.p[0].zw;
    let taps = vec2i(max(ceil(ratio * 0.5), vec2f(1.0)));
    let corner = floor(in.position.xy) * ratio;
    let step = ratio / vec2f(taps);
    var sum = vec3f(0.0);
    for (var y = 0; y < taps.y; y = y + 1) {
        for (var x = 0; x < taps.x; x = x + 1) {
            let at = corner + (vec2f(f32(x), f32(y)) + 0.5) * step;
            let uv = at / u.p[0].xy;
            if (uv.x >= u.p[2].x && uv.x < u.p[2].z && uv.y >= u.p[2].y && uv.y < u.p[2].w) {
                sum = sum + max(textureSampleLevel(glow_source, linear_clamp, uv, 0.0).rgb, vec3f(0.0));
            }
        }
    }
    return vec4f(sum / f32(taps.x * taps.y) * u.p[1].x, 1.0);
}

// ---- program cs_glow_down
// Coalesced compute version of glow_down for large reduction factors: each 8 x 8 workgroup computes
// one output texel, splitting its bilinear tap grid across the 64 invocations and reducing in
// workgroup memory. p[0]: source size, output size; p[1].x: factor; p[2]: normalized source window.
@group(0) @binding(2) var glow_source: texture_2d<f32>;
@group(0) @binding(3) var glow_out: texture_storage_2d<rgba16float, write>;

var<workgroup> sh_glow: array<vec3f, 64>;

@compute @workgroup_size(8, 8, 1)
fn cs_glow_down(
    @builtin(workgroup_id) wg_id: vec3u,
    @builtin(local_invocation_id) lid: vec3u,
    @builtin(local_invocation_index) lidx: u32,
) {
    let q = vec2i(wg_id.xy);
    let dw = i32(u.p[0].z);
    let dh = i32(u.p[0].w);
    if (q.x >= dw || q.y >= dh) {
        return;
    }
    let ratio = u.p[0].xy / u.p[0].zw;
    let taps = vec2i(max(ceil(ratio * 0.5), vec2f(1.0)));
    let corner = vec2f(q) * ratio;
    let step = ratio / vec2f(taps);
    let inv_src = 1.0 / u.p[0].xy;
    let uv_min = (corner + 0.5 * step) * inv_src;
    let uv_max = (corner + (vec2f(taps) - 0.5) * step) * inv_src;
    if (uv_max.x < u.p[2].x || uv_min.x >= u.p[2].z || uv_max.y < u.p[2].y || uv_min.y >= u.p[2].w) {
        if (lidx == 0u) {
            textureStore(glow_out, q, vec4f(0.0, 0.0, 0.0, 1.0));
        }
        return;
    }
    let all_inside = uv_min.x >= u.p[2].x && uv_max.x < u.p[2].z &&
                     uv_min.y >= u.p[2].y && uv_max.y < u.p[2].w;
    var sum = vec3f(0.0);
    if (all_inside) {
        for (var y = i32(lid.y); y < taps.y; y = y + 8) {
            let uv_y = (corner.y + (f32(y) + 0.5) * step.y) * inv_src.y;
            for (var x = i32(lid.x); x < taps.x; x = x + 8) {
                let uv_x = (corner.x + (f32(x) + 0.5) * step.x) * inv_src.x;
                sum = sum + max(textureSampleLevel(glow_source, linear_clamp, vec2f(uv_x, uv_y), 0.0).rgb, vec3f(0.0));
            }
        }
    } else {
        for (var y = i32(lid.y); y < taps.y; y = y + 8) {
            let uv_y = (corner.y + (f32(y) + 0.5) * step.y) * inv_src.y;
            if (uv_y < u.p[2].y || uv_y >= u.p[2].w) {
                continue;
            }
            for (var x = i32(lid.x); x < taps.x; x = x + 8) {
                let uv_x = (corner.x + (f32(x) + 0.5) * step.x) * inv_src.x;
                if (uv_x >= u.p[2].x && uv_x < u.p[2].z) {
                    sum = sum + max(textureSampleLevel(glow_source, linear_clamp, vec2f(uv_x, uv_y), 0.0).rgb, vec3f(0.0));
                }
            }
        }
    }
    sh_glow[lidx] = sum;
    workgroupBarrier();
    for (var stride = 32u; stride > 0u; stride = stride >> 1u) {
        if (lidx < stride) {
            sh_glow[lidx] = sh_glow[lidx] + sh_glow[lidx + stride];
        }
        workgroupBarrier();
    }
    if (lidx == 0u) {
        textureStore(glow_out, q, vec4f(sh_glow[0] / f32(taps.x * taps.y) * u.p[1].x, 1.0));
    }
}

// ---- program cs_glow_down_1t
// Single-thread-per-texel compute version of glow_down for small-to-medium reduction factors
// (taps.x * taps.y <= 36, including 4K -> 384 x 224 and all pyramid downsamples).
// p[0]: source size, output size; p[1].x: factor; p[2]: normalized source window.
@group(0) @binding(2) var glow_source: texture_2d<f32>;
@group(0) @binding(3) var glow_out: texture_storage_2d<rgba16float, write>;

@compute @workgroup_size(8, 8, 1)
fn cs_glow_down_1t(@builtin(global_invocation_id) gid: vec3u) {
    let q = vec2i(gid.xy);
    let dw = i32(u.p[0].z);
    let dh = i32(u.p[0].w);
    if (q.x >= dw || q.y >= dh) {
        return;
    }
    let ratio = u.p[0].xy / u.p[0].zw;
    let taps = vec2i(max(ceil(ratio * 0.5), vec2f(1.0)));
    let corner = vec2f(q) * ratio;
    let step = ratio / vec2f(taps);
    let inv_src = 1.0 / u.p[0].xy;
    let uv_min = (corner + 0.5 * step) * inv_src;
    let uv_max = (corner + (vec2f(taps) - 0.5) * step) * inv_src;
    if (uv_max.x < u.p[2].x || uv_min.x >= u.p[2].z || uv_max.y < u.p[2].y || uv_min.y >= u.p[2].w) {
        textureStore(glow_out, q, vec4f(0.0, 0.0, 0.0, 1.0));
        return;
    }
    let all_inside = uv_min.x >= u.p[2].x && uv_max.x < u.p[2].z &&
                     uv_min.y >= u.p[2].y && uv_max.y < u.p[2].w;
    var sum = vec3f(0.0);
    if (all_inside) {
        for (var y = 0; y < taps.y; y = y + 1) {
            let uv_y = (corner.y + (f32(y) + 0.5) * step.y) * inv_src.y;
            for (var x = 0; x < taps.x; x = x + 1) {
                let uv_x = (corner.x + (f32(x) + 0.5) * step.x) * inv_src.x;
                sum = sum + max(textureSampleLevel(glow_source, linear_clamp, vec2f(uv_x, uv_y), 0.0).rgb, vec3f(0.0));
            }
        }
    } else {
        for (var y = 0; y < taps.y; y = y + 1) {
            let uv_y = (corner.y + (f32(y) + 0.5) * step.y) * inv_src.y;
            if (uv_y < u.p[2].y || uv_y >= u.p[2].w) {
                continue;
            }
            for (var x = 0; x < taps.x; x = x + 1) {
                let uv_x = (corner.x + (f32(x) + 0.5) * step.x) * inv_src.x;
                if (uv_x >= u.p[2].x && uv_x < u.p[2].z) {
                    sum = sum + max(textureSampleLevel(glow_source, linear_clamp, vec2f(uv_x, uv_y), 0.0).rgb, vec3f(0.0));
                }
            }
        }
    }
    textureStore(glow_out, q, vec4f(sum / f32(taps.x * taps.y) * u.p[1].x, 1.0));
}

// ---- program cs_glow_spread
// Compute version of glow_spread, batched into the same compute pass as cs_glow_down.
@group(0) @binding(2) var spread_before: texture_2d<f32>;
@group(0) @binding(3) var spread_copies: texture_2d<f32>;
@group(0) @binding(4) var spread_out: texture_storage_2d<rgba16float, write>;

@compute @workgroup_size(8, 8, 1)
fn cs_glow_spread(@builtin(global_invocation_id) gid: vec3u) {
    let p = vec2i(gid.xy);
    let out_dims = vec2i(textureDimensions(spread_out));
    if (p.x >= out_dims.x || p.y >= out_dims.y) {
        return;
    }
    let q = vec2f(p) + 0.5;
    var rgb = vec3f(0.0);
    if (u.p[0].x > 0.0) {
        rgb = textureLoad(spread_before, p, 0).rgb * u.p[0].x;
    }
    let scale = u.p[1].xy / vec2f(textureDimensions(spread_copies));
    let o = u.p[0].z;
    let copies = i32(u.p[0].w);
    let factor = u.p[0].y;
    for (var i = 0; i < copies; i = i + 1) {
        let a = select(-o, o, (i & 1) == 1);
        let b = select(-o, o, (i & 2) == 2);
        var shift = vec2f(a, b);
        if (i >= 4) {
            shift = select(vec2f(a, 0.0), vec2f(0.0, a), (i & 2) == 2);
        }
        rgb = rgb + dead_zone(textureSampleLevel(spread_copies, linear_clamp, (q - shift) * scale, 0.0).rgb * factor);
    }
    textureStore(spread_out, p, vec4f(min(rgb, vec3f(1.0)), 1.0));
}

// ---- program cs_glow_bloom_upsample
// Compute version of glow_bloom_upsample. p[0].xy: output texture size.
@group(0) @binding(2) var glow_pyramid: texture_2d<f32>;
@group(0) @binding(3) var bloom_up_out: texture_storage_2d<rgba16float, write>;

@compute @workgroup_size(8, 8, 1)
fn cs_glow_bloom_upsample(@builtin(global_invocation_id) gid: vec3u) {
    let p = vec2i(gid.xy);
    let out_dims = vec2i(u.p[0].xy);
    if (p.x >= out_dims.x || p.y >= out_dims.y) {
        return;
    }
    let uv = (vec2f(p) + 0.5) / u.p[0].xy;
    let k = 127.0 / 128.0;
    let rgb = dead_zone(bspline(glow_pyramid, uv) * (k * k));
    textureStore(bloom_up_out, p, vec4f(rgb, 1.0));
}

// ---- program cs_glow_light_combine
// Compute version of glow_light_combine. p[0].xy: output texture size.
@group(0) @binding(2) var combine_near: texture_2d<f32>;
@group(0) @binding(3) var combine_far: texture_2d<f32>;
@group(0) @binding(4) var combine_out: texture_storage_2d<rgba16float, write>;

@compute @workgroup_size(8, 8, 1)
fn cs_glow_light_combine(@builtin(global_invocation_id) gid: vec3u) {
    let p = vec2i(gid.xy);
    let out_dims = vec2i(u.p[0].xy);
    if (p.x >= out_dims.x || p.y >= out_dims.y) {
        return;
    }
    let uv = (vec2f(p) + 0.5) / u.p[0].xy;
    let light = bspline(combine_near, uv) * 0.5 + bspline(combine_far, uv) * 0.5;
    textureStore(combine_out, p, vec4f(light, 1.0));
}

// ---- program glow_spread
// A level of the original glow's pyramid of blurs, at its own size: the level before (p[0].x 1, or
// nothing at 0), and the copies of a smaller level brought up to this size by its bilinear filter
// and shifted around each texel by an offset of this level's texels, each times the copies'
// factor through the dead zone of the original's 8-bit steps, the sum held at 1 as its 8-bit pages
// held it. p[0]: the level before, the copies' factor, the offset, the copies (8 around, 4 on the
// diagonals); p[1]: the smaller level's texels per texel of this one.
@group(0) @binding(2) var spread_before: texture_2d<f32>;
@group(0) @binding(3) var spread_copies: texture_2d<f32>;

@fragment
fn glow_spread(in: ImageOut) -> @location(0) vec4f {
    let q = in.position.xy;
    var rgb = textureLoad(spread_before, vec2i(q), 0).rgb * u.p[0].x;
    let size = vec2f(textureDimensions(spread_copies));
    let o = u.p[0].z;
    let copies = i32(u.p[0].w);
    for (var i = 0; i < copies; i = i + 1) {
        // The four diagonals first, then the four sides.
        let a = select(-o, o, (i & 1) == 1);
        let b = select(-o, o, (i & 2) == 2);
        var shift = vec2f(a, b);
        if (i >= 4) {
            shift = select(vec2f(a, 0.0), vec2f(0.0, a), (i & 2) == 2);
        }
        let at = (q - shift) * u.p[1].xy;
        rgb = rgb + dead_zone(textureSampleLevel(spread_copies, linear_clamp, at / size, 0.0).rgb * u.p[0].y);
    }
    return vec4f(min(rgb, vec3f(1.0)), 1.0);
}

// ---- program glow_apply
// The original glow's last step, smoothed: its pyramid brought to the picture's size by a cubic
// B-spline and added at 127 of 128 twice through the dead zone, times the bloom's strength. The
// blend adds it to the picture, which holds at white as the original's page did. p[0]: the
// strength, the dither (1 on); p[1]: the picture's size; p[2]: normalized window (x0, y0, x1, y1).
@group(0) @binding(2) var glow_pyramid: texture_2d<f32>;

@fragment
fn glow_apply(in: ImageOut) -> @location(0) vec4f {
    let uv = in.position.xy / u.p[1].xy;
    if (uv.x < u.p[2].x || uv.x >= u.p[2].z || uv.y < u.p[2].y || uv.y >= u.p[2].w) {
        discard;
    }
    let k = 127.0 / 128.0;
    var rgb = dead_zone(bspline(glow_pyramid, uv) * (k * k)) * u.p[0].x;
    if (all(rgb <= vec3f(0.0))) {
        discard;
    }
    if (u.p[0].y > 0.5) {
        rgb = rgb + vec3f((gradient_noise(in.position.xy) - 0.5) / 255.0);
    }
    return vec4f(max(rgb, vec3f(0.0)), 0.0);
}

// ---- program glow_bloom_upsample
// Pre-evaluates the cubic B-spline and dead zone of the bloom pyramid on a texture at twice the
// pyramid's size, so glow_apply_fast can sample it with a single hardware bilinear tap at high
// target resolutions. p[0].xy: output texture size.
@group(0) @binding(2) var glow_pyramid: texture_2d<f32>;

@fragment
fn glow_bloom_upsample(in: ImageOut) -> @location(0) vec4f {
    let uv = in.position.xy / u.p[0].xy;
    let k = 127.0 / 128.0;
    let rgb = dead_zone(bspline(glow_pyramid, uv) * (k * k));
    return vec4f(rgb, 1.0);
}

// ---- program glow_apply_fast
// Applies the pre-upsampled bloom texture (glow_bloom_upsample) with a single bilinear sample and
// optional dither, added to the picture by the blend. p[0]: the strength, the dither (1 on); p[1]:
// the picture's size; p[2]: normalized window (x0, y0, x1, y1).
@group(0) @binding(2) var glow_pyramid_up: texture_2d<f32>;

@fragment
fn glow_apply_fast(in: ImageOut) -> @location(0) vec4f {
    let uv = in.position.xy / u.p[1].xy;
    if (uv.x < u.p[2].x || uv.x >= u.p[2].z || uv.y < u.p[2].y || uv.y >= u.p[2].w) {
        discard;
    }
    var rgb = textureSampleLevel(glow_pyramid_up, linear_clamp, uv, 0.0).rgb * u.p[0].x;
    if (all(rgb <= vec3f(0.0))) {
        discard;
    }
    if (u.p[0].y > 0.5) {
        rgb = rgb + vec3f((gradient_noise(in.position.xy) - 0.5) / 255.0);
    }
    return vec4f(max(rgb, vec3f(0.0)), 0.0);
}

// ---- program glow_copies
// Shifted copies of a picture added up in one pass (zr_fx_add_copies): what the copies drawn one
// after another as sprites give, each in whole levels as the draws compute them (draw.wgsl,
// integer_color): the texel modulated by the vertex color and taken by the fixed alpha, each
// product rounded down. The blend adds the sum to the target, which holds at white as after the
// last of the copies. p[0]: the texture coordinates at the rectangles' left, right, top and bottom
// edges; p[1]: the vertex color on the scale 0 to 255, and the fixed alpha / 128; p[2].x: the count
// of copies; p[3] on: each copy's left, right, top and bottom edges in pixels of the target. A
// pixel takes a copy whose rectangle holds its middle, the left and top edges included, at the
// coordinates interpolated along the rectangle.
@group(0) @binding(2) var copies_source: texture_2d<f32>;

@fragment
fn glow_copies(in: ImageOut) -> @location(0) vec4f {
    let at = in.position.xy;
    let count = u32(u.p[2].x);
    let cv = u.p[1].xyz;
    var sum = vec3f(0.0);
    for (var i = 0u; i < count; i++) {
        let r = u.p[3u + i];
        if (at.x < r.x || at.x >= r.y || at.y < r.z || at.y >= r.w) {
            continue;
        }
        let uv = vec2f(u.p[0].x + (at.x - r.x) / (r.y - r.x) * (u.p[0].y - u.p[0].x),
                       u.p[0].z + (at.y - r.z) / (r.w - r.z) * (u.p[0].w - u.p[0].z));
        let ct = floor(textureSampleLevel(copies_source, linear_clamp, uv, 0.0).rgb * 255.0 + 0.5);
        let rgb = floor(min(ct * cv / 128.0, vec3f(255.0)));
        sum = sum + floor(min(rgb * u.p[1].w, vec3f(255.0)));
    }
    return vec4f(min(sum, vec3f(255.0)) / 255.0, 0.0);
}

// ---- program glow_light_combine
// Evaluates the cubic B-spline sum of the two wide glow-light levels once on a grid four times
// finer than light_near, so glow_light can read it with a single bilinear sample at target size.
// p[0].xy: output texture size.
@group(0) @binding(2) var combine_near: texture_2d<f32>;
@group(0) @binding(3) var combine_far: texture_2d<f32>;

@fragment
fn glow_light_combine(in: ImageOut) -> @location(0) vec4f {
    let uv = in.position.xy / u.p[0].xy;
    let light = bspline(combine_near, uv) * 0.5 + bspline(combine_far, uv) * 0.5;
    return vec4f(light, 1.0);
}

// ---- program glow_light
// The light of the glowing parts on the surfaces around them: the pre-combined cubic B-spline of
// the two wide levels sampled bilinearly, times the surface's color before light (the base color
// output), where a surface wrote one. The blend screens it over the picture (the picture's own
// brightness held back from it), so that already bright places are hardly lifted. p[0]: the light's
// strength, the dither (1 on); p[1]: the picture's size.
@group(0) @binding(2) var light_combined: texture_2d<f32>;
@group(0) @binding(3) var light_base: texture_2d<f32>;

@fragment
fn glow_light(in: ImageOut) -> @location(0) vec4f {
    let uv = in.position.xy / u.p[1].xy;
    if (uv.x < u.p[2].x || uv.x >= u.p[2].z || uv.y < u.p[2].y || uv.y >= u.p[2].w) {
        discard;
    }
    let light = textureSampleLevel(light_combined, linear_clamp, uv, 0.0).rgb;
    if (all(light <= vec3f(0.0))) {
        discard;
    }
    let base = textureLoad(light_base, vec2i(in.position.xy), 0);
    if (base.a < 0.25) {
        discard;
    }
    var rgb = light * base.rgb * (1.5 * u.p[0].x);
    if (all(rgb <= vec3f(0.0))) {
        discard;
    }
    if (u.p[0].y > 0.5) {
        rgb = rgb + vec3f((gradient_noise(in.position.xy) - 0.5) / 255.0);
    }
    return vec4f(clamp(rgb, vec3f(0.0), vec3f(1.0)), 0.0);
}

// ---- program glow_light_safe
// Read-modify-write version of glow_light for RGBA16F targets (both Classic and HDR): reads the
// current picture from light_picture and composites glow light with safe screen (dst + src *
// max(1 - max(dst, 0), 0)) so [0, 1] matches Classic SCREEN identically while dst > 1.0 (e.g.
// right after glow_apply ADD) never subtracts or over-brightens.
@group(0) @binding(2) var light_combined: texture_2d<f32>;
@group(0) @binding(3) var light_base: texture_2d<f32>;
@group(0) @binding(4) var light_picture: texture_2d<f32>;

@fragment
fn glow_light_safe(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    let own = textureLoad(light_picture, p, 0);
    let uv = in.position.xy / u.p[1].xy;
    if (uv.x < u.p[2].x || uv.x >= u.p[2].z || uv.y < u.p[2].y || uv.y >= u.p[2].w) {
        return own;
    }
    let light = textureSampleLevel(light_combined, linear_clamp, uv, 0.0).rgb;
    if (all(light <= vec3f(0.0))) {
        return own;
    }
    let base = textureLoad(light_base, p, 0);
    if (base.a < 0.25) {
        return own;
    }
    var rgb = light * base.rgb * (1.5 * u.p[0].x);
    if (all(rgb <= vec3f(0.0))) {
        return own;
    }
    if (u.p[0].y > 0.5) {
        rgb = rgb + vec3f((gradient_noise(in.position.xy) - 0.5) / 255.0);
    }
    let contrib = clamp(rgb, vec3f(0.0), vec3f(1.0));
    let atten = max(vec3f(1.0) - max(own.rgb, vec3f(0.0)), vec3f(0.0));
    return vec4f(own.rgb + contrib * atten, own.a);
}

// ---- program area_resolve
// The picture of supersampling brought down by the area filter (area.wgsl): each pixel the mean of
// the source pixels under it. p[0].xy: source pixels for one pixel along each side; p[0].zw: the
// source position of the first pixel's corner (0 for the whole picture, the corner of a part of it).
@group(0) @binding(2) var area_source: texture_2d<f32>;

@fragment
fn area_resolve(in: ImageOut) -> @location(0) vec4f {
    let ratio = u.p[0].xy;
    let lo = u.p[0].zw + floor(in.position.xy) * ratio;
    if (u.p[1].x > 0.5) {
        return area_mean_linear(area_source, linear_clamp, lo, lo + ratio, 1e30);
    }
    return area_mean(area_source, lo, lo + ratio, 1e30);
}

// ---- program smaa_edges
// SMAA 1x (Jimenez, Echevarria, Sousa and Gutierrez, "SMAA: Enhanced Subpixel Morphological
// Antialiasing", 2012): the three programs smaa_edges, smaa_weights and smaa_blend follow the
// reference SMAA.hlsl (https://github.com/iryoku/smaa), whose notice reads:
//   Copyright (C) 2013 Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro and Diego
//   Gutierrez. Permission is hereby granted, free of charge, to any person obtaining a copy of this
//   software and associated documentation files (the "Software"), to deal in the Software without
//   restriction, including without limitation the rights to use, copy, modify, merge, publish,
//   distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
//   Software is furnished to do so, subject to the following conditions: The above copyright notice
//   and this permission notice shall be included in all copies or substantial portions of the
//   Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND (the whole text is in
//   licenses/smaa/LICENSE.txt).
// The luma edge detection of the reference: a pixel has an edge on its left (red) or top (green) side
// where the luma steps by the threshold and the step is at least half the largest one around it.
// p[0]: 1 / width, 1 / height, width, height. p[1].x: the threshold.
@group(0) @binding(2) var smaa_color: texture_2d<f32>;

fn smaa_luma(p: vec2i, last: vec2i) -> f32 {
    let raw = textureLoad(smaa_color, clamp(p, vec2i(0), last), 0).rgb;
    var c = select(vec3f(0.0), min(raw, vec3f(65504.0)), raw > vec3f(0.0));
    if (u.p[2].x > 0.5) {
        let excess = max(c - vec3f(1.0), vec3f(0.0));
        c = select(c, vec3f(1.0) + excess / (vec3f(1.0) + excess), c > vec3f(1.0));
    }
    return dot(c, vec3f(0.2126, 0.7152, 0.0722));
}

@fragment
fn smaa_edges(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(floor(in.position.xy));
    let last = vec2i(u.p[0].zw) - vec2i(1);
    let threshold = vec2f(u.p[1].x);
    let l = smaa_luma(p, last);
    let left = smaa_luma(p + vec2i(-1, 0), last);
    let top = smaa_luma(p + vec2i(0, -1), last);
    let near = abs(vec2f(l) - vec2f(left, top));
    var edges = step(threshold, near);
    if (edges.x + edges.y == 0.0) {
        discard;
    }
    let right = smaa_luma(p + vec2i(1, 0), last);
    let bottom = smaa_luma(p + vec2i(0, 1), last);
    var max_delta = max(near, abs(vec2f(l) - vec2f(right, bottom)));
    let left_left = smaa_luma(p + vec2i(-2, 0), last);
    let top_top = smaa_luma(p + vec2i(0, -2), last);
    max_delta = max(max_delta, abs(vec2f(left, top) - vec2f(left_left, top_top)));
    let final_delta = max(max_delta.x, max_delta.y);
    // The local contrast adaptation of the reference (a factor of 2).
    edges = edges * step(vec2f(final_delta), 2.0 * near);
    if (edges.x + edges.y == 0.0) {
        discard;
    }
    return vec4f(edges, 0.0, 0.0);
}

// ---- program smaa_weights
// The blending weights of SMAA 1x (see smaa_edges for the reference and its notice): along each edge
// the distances to its ends and the crossing edges there give the pattern, and the area texture the
// share of the pixel on each side of the line that the pattern's real edge would cover. Diagonal
// patterns first, then horizontal and vertical ones, with the corners rounded.
// p[0]: 1 / width, 1 / height, width, height. p[1]: the threshold, the steps of the search, the
// steps of the diagonal search (0: none), the rounding of the corners in percent (below 0: none).
@group(0) @binding(2) var smaa_edges_tex: texture_2d<f32>;
@group(0) @binding(3) var smaa_area: texture_2d<f32>;
@group(0) @binding(4) var smaa_search: texture_2d<f32>;

const SMAA_AREA_PIXEL: vec2f = vec2f(1.0 / 160.0, 1.0 / 560.0);
const SMAA_AREA_MAX_DISTANCE: f32 = 16.0;
const SMAA_AREA_MAX_DISTANCE_DIAG: f32 = 20.0;
const SMAA_SEARCH_SIZE: vec2f = vec2f(66.0, 33.0);
const SMAA_SEARCH_PACKED_SIZE: vec2f = vec2f(64.0, 16.0);

fn smaa_rt() -> vec4f {
    return u.p[0];
}

// The edges at a point, filtered: between two pixels the mean of their edges.
fn smaa_e(c: vec2f) -> vec2f {
    return textureSampleLevel(smaa_edges_tex, linear_clamp, c, 0.0).rg;
}

// smaa_e moved by a number of pixels.
fn smaa_e_at(c: vec2f, offset: vec2f) -> vec2f {
    return smaa_e(c + offset * smaa_rt().xy);
}

fn smaa_decode_diag(e: vec2f) -> vec2f {
    return round(vec2f(e.x * abs(5.0 * e.x - 5.0 * 0.75), e.y));
}

fn smaa_decode_diag4(e: vec4f) -> vec4f {
    return round(vec4f(e.x * abs(5.0 * e.x - 5.0 * 0.75), e.y, e.z * abs(5.0 * e.z - 5.0 * 0.75), e.w));
}

// The diagonal searches: how far the diagonal line runs in a direction (x) and the edge found at its
// end (y), with the last edges read in e.
fn smaa_search_diag1(texcoord: vec2f, dir: vec2f, e: ptr<function, vec2f>) -> vec2f {
    var coord = vec4f(texcoord, -1.0, 1.0);
    let t = vec3f(smaa_rt().xy, 1.0);
    let steps = u.p[1].z;
    loop {
        if (!(coord.z < steps - 1.0 && coord.w > 0.9)) {
            break;
        }
        let moved = t * vec3f(dir, 1.0) + coord.xyz;
        coord = vec4f(moved, coord.w);
        *e = smaa_e(coord.xy);
        coord.w = dot(*e, vec2f(0.5, 0.5));
    }
    return coord.zw;
}

fn smaa_search_diag2(texcoord: vec2f, dir: vec2f, e: ptr<function, vec2f>) -> vec2f {
    var coord = vec4f(texcoord, -1.0, 1.0);
    coord.x += 0.25 * smaa_rt().x;
    let t = vec3f(smaa_rt().xy, 1.0);
    let steps = u.p[1].z;
    loop {
        if (!(coord.z < steps - 1.0 && coord.w > 0.9)) {
            break;
        }
        let moved = t * vec3f(dir, 1.0) + coord.xyz;
        coord = vec4f(moved, coord.w);
        *e = smaa_decode_diag(smaa_e(coord.xy));
        coord.w = dot(*e, vec2f(0.5, 0.5));
    }
    return coord.zw;
}

fn smaa_area_diag(dist: vec2f, e: vec2f, offset: f32) -> vec2f {
    var texcoord = vec2f(SMAA_AREA_MAX_DISTANCE_DIAG) * e + dist;
    texcoord = SMAA_AREA_PIXEL * texcoord + 0.5 * SMAA_AREA_PIXEL;
    texcoord.x += 0.5;
    texcoord.y += offset / 7.0;
    return textureSampleLevel(smaa_area, linear_clamp, texcoord, 0.0).rg;
}

fn smaa_diag_weights(texcoord: vec2f, e: vec2f) -> vec2f {
    let rt = smaa_rt();
    var weights = vec2f(0.0);
    var d = vec4f(0.0);
    var end = vec2f(0.0);
    if (e.x > 0.0) {
        let r = smaa_search_diag1(texcoord, vec2f(-1.0, 1.0), &end);
        d.x = r.x + select(0.0, 1.0, end.y > 0.9);
        d.z = r.y;
    }
    let r2 = smaa_search_diag1(texcoord, vec2f(1.0, -1.0), &end);
    d.y = r2.x;
    d.w = r2.y;
    if (d.x + d.y > 2.0) {
        let coords = vec4f(-d.x + 0.25, d.x, d.y, -d.y - 0.25) * rt.xyxy + texcoord.xyxy;
        let raw = vec4f(smaa_e_at(coords.xy, vec2f(-1.0, 0.0)), smaa_e_at(coords.zw, vec2f(1.0, 0.0)));
        let dc = smaa_decode_diag4(raw);
        let c = vec4f(dc.y, dc.x, dc.w, dc.z);
        var cc = 2.0 * c.xz + c.yw;
        cc = select(cc, vec2f(0.0), d.zw >= vec2f(0.9));
        weights += smaa_area_diag(d.xy, cc, 0.0);
    }
    let r3 = smaa_search_diag2(texcoord, vec2f(-1.0, -1.0), &end);
    d.x = r3.x;
    d.z = r3.y;
    if (smaa_e_at(texcoord, vec2f(1.0, 0.0)).x > 0.0) {
        let r4 = smaa_search_diag2(texcoord, vec2f(1.0, 1.0), &end);
        d.y = r4.x + select(0.0, 1.0, end.y > 0.9);
        d.w = r4.y;
    } else {
        d.y = 0.0;
        d.w = 0.0;
    }
    if (d.x + d.y > 2.0) {
        let coords = vec4f(-d.x, -d.x, d.y, d.y) * rt.xyxy + texcoord.xyxy;
        let right = smaa_e_at(coords.zw, vec2f(1.0, 0.0));
        let c = vec4f(smaa_e_at(coords.xy, vec2f(-1.0, 0.0)).y, smaa_e_at(coords.xy, vec2f(0.0, -1.0)).x, right.y,
                      right.x);
        var cc = 2.0 * c.xz + c.yw;
        cc = select(cc, vec2f(0.0), d.zw >= vec2f(0.9));
        weights += smaa_area_diag(d.xy, cc, 0.0).yx;
    }
    return weights;
}

// How much length the last step of a search adds (0, 1 or 2), from the edges it read last.
fn smaa_search_length(e: vec2f, offset: f32) -> f32 {
    var scale = SMAA_SEARCH_SIZE * vec2f(0.5, -1.0);
    var bias = SMAA_SEARCH_SIZE * vec2f(offset, 1.0);
    scale += vec2f(-1.0, 1.0);
    bias += vec2f(0.5, -0.5);
    scale /= SMAA_SEARCH_PACKED_SIZE;
    bias /= SMAA_SEARCH_PACKED_SIZE;
    return textureSampleLevel(smaa_search, linear_clamp, scale * e + bias, 0.0).r;
}

fn smaa_search_x_left(start: vec2f, end: f32) -> f32 {
    var texcoord = start;
    var e = vec2f(0.0, 1.0);
    loop {
        if (!(texcoord.x > end && e.y > 0.8281 && e.x == 0.0)) {
            break;
        }
        e = smaa_e(texcoord);
        texcoord = -vec2f(2.0, 0.0) * smaa_rt().xy + texcoord;
    }
    let offset = -(255.0 / 127.0) * smaa_search_length(e, 0.0) + 3.25;
    return smaa_rt().x * offset + texcoord.x;
}

fn smaa_search_x_right(start: vec2f, end: f32) -> f32 {
    var texcoord = start;
    var e = vec2f(0.0, 1.0);
    loop {
        if (!(texcoord.x < end && e.y > 0.8281 && e.x == 0.0)) {
            break;
        }
        e = smaa_e(texcoord);
        texcoord = vec2f(2.0, 0.0) * smaa_rt().xy + texcoord;
    }
    let offset = -(255.0 / 127.0) * smaa_search_length(e, 0.5) + 3.25;
    return -smaa_rt().x * offset + texcoord.x;
}

fn smaa_search_y_up(start: vec2f, end: f32) -> f32 {
    var texcoord = start;
    var e = vec2f(1.0, 0.0);
    loop {
        if (!(texcoord.y > end && e.x > 0.8281 && e.y == 0.0)) {
            break;
        }
        e = smaa_e(texcoord);
        texcoord = -vec2f(0.0, 2.0) * smaa_rt().xy + texcoord;
    }
    let offset = -(255.0 / 127.0) * smaa_search_length(e.yx, 0.0) + 3.25;
    return smaa_rt().y * offset + texcoord.y;
}

fn smaa_search_y_down(start: vec2f, end: f32) -> f32 {
    var texcoord = start;
    var e = vec2f(1.0, 0.0);
    loop {
        if (!(texcoord.y < end && e.x > 0.8281 && e.y == 0.0)) {
            break;
        }
        e = smaa_e(texcoord);
        texcoord = vec2f(0.0, 2.0) * smaa_rt().xy + texcoord;
    }
    let offset = -(255.0 / 127.0) * smaa_search_length(e.yx, 0.5) + 3.25;
    return -smaa_rt().y * offset + texcoord.y;
}

// The areas on each side of the edge for a line of these distances to its ends and crossing edges.
fn smaa_area_of(dist: vec2f, e1: f32, e2: f32, offset: f32) -> vec2f {
    var texcoord = vec2f(SMAA_AREA_MAX_DISTANCE) * round(4.0 * vec2f(e1, e2)) + dist;
    texcoord = SMAA_AREA_PIXEL * texcoord + 0.5 * SMAA_AREA_PIXEL;
    texcoord.y = offset / 7.0 + texcoord.y;
    return textureSampleLevel(smaa_area, linear_clamp, texcoord, 0.0).rg;
}

fn smaa_corner_horizontal(weights: vec2f, texcoord: vec4f, d: vec2f) -> vec2f {
    let corner = u.p[1].w;
    if (corner < 0.0) {
        return weights;
    }
    let left_right = step(d.xy, d.yx);
    let rounding = (1.0 - corner / 100.0) * left_right / (left_right.x + left_right.y);
    var factor = vec2f(1.0);
    factor.x -= rounding.x * smaa_e_at(texcoord.xy, vec2f(0.0, 1.0)).x;
    factor.x -= rounding.y * smaa_e_at(texcoord.zw, vec2f(1.0, 1.0)).x;
    factor.y -= rounding.x * smaa_e_at(texcoord.xy, vec2f(0.0, -2.0)).x;
    factor.y -= rounding.y * smaa_e_at(texcoord.zw, vec2f(1.0, -2.0)).x;
    return weights * clamp(factor, vec2f(0.0), vec2f(1.0));
}

fn smaa_corner_vertical(weights: vec2f, texcoord: vec4f, d: vec2f) -> vec2f {
    let corner = u.p[1].w;
    if (corner < 0.0) {
        return weights;
    }
    let left_right = step(d.xy, d.yx);
    let rounding = (1.0 - corner / 100.0) * left_right / (left_right.x + left_right.y);
    var factor = vec2f(1.0);
    factor.x -= rounding.x * smaa_e_at(texcoord.xy, vec2f(1.0, 0.0)).y;
    factor.x -= rounding.y * smaa_e_at(texcoord.zw, vec2f(1.0, 1.0)).y;
    factor.y -= rounding.x * smaa_e_at(texcoord.xy, vec2f(-2.0, 0.0)).y;
    factor.y -= rounding.y * smaa_e_at(texcoord.zw, vec2f(-2.0, 1.0)).y;
    return weights * clamp(factor, vec2f(0.0), vec2f(1.0));
}

@fragment
fn smaa_weights(in: ImageOut) -> @location(0) vec4f {
    let rt = smaa_rt();
    let texcoord = in.position.xy * rt.xy;
    var e = smaa_e(texcoord);
    if (e.x == 0.0 && e.y == 0.0) {
        discard;
    }
    let pixcoord = in.position.xy;
    let steps = u.p[1].y;
    let offset0 = rt.xyxy * vec4f(-0.25, -0.125, 1.25, -0.125) + texcoord.xyxy;
    let offset1 = rt.xyxy * vec4f(-0.125, -0.25, -0.125, 1.25) + texcoord.xyxy;
    let offset2 = rt.xxyy * vec4f(-2.0, 2.0, -2.0, 2.0) * steps + vec4f(offset0.xz, offset1.yw);
    var weights = vec4f(0.0);
    if (e.y > 0.0) {
        // An edge at the top: a diagonal first, else a horizontal line.
        if (u.p[1].z > 0.0) {
            let diag = smaa_diag_weights(texcoord, e);
            weights.x = diag.x;
            weights.y = diag.y;
        }
        if (weights.x == -weights.y) {
            var coords = vec3f(smaa_search_x_left(offset0.xy, offset2.x), offset1.y, 0.0);
            var d = vec2f(coords.x, 0.0);
            let e1 = smaa_e(coords.xy).x;
            coords.z = smaa_search_x_right(offset0.zw, offset2.y);
            d.y = coords.z;
            d = abs(round(rt.zz * d - pixcoord.xx));
            let e2 = smaa_e_at(coords.zy, vec2f(1.0, 0.0)).x;
            var w = smaa_area_of(sqrt(d), e1, e2, 0.0);
            coords.y = texcoord.y;
            w = smaa_corner_horizontal(w, coords.xyzy, d);
            weights.x = w.x;
            weights.y = w.y;
        } else {
            e.x = 0.0;
        }
    }
    if (e.x > 0.0) {
        // An edge at the left: a vertical line.
        var coords = vec3f(offset0.x, smaa_search_y_up(offset1.xy, offset2.z), 0.0);
        var d = vec2f(coords.y, 0.0);
        let e1 = smaa_e(coords.xy).y;
        coords.z = smaa_search_y_down(offset1.zw, offset2.w);
        d.y = coords.z;
        d = abs(round(rt.ww * d - pixcoord.yy));
        let e2 = smaa_e_at(coords.xz, vec2f(0.0, 1.0)).y;
        var w = smaa_area_of(sqrt(d), e1, e2, 0.0);
        coords.x = texcoord.x;
        w = smaa_corner_vertical(w, coords.xyxz, d);
        weights.z = w.x;
        weights.w = w.y;
    }
    return weights;
}

// ---- program smaa_blend
// The neighbourhood blending of SMAA 1x (see smaa_edges for the reference and its notice): each pixel
// mixed with the neighbour across its strongest edge by that edge's weight, through the linear
// filter. A pixel without weights keeps its stored value exactly, and every pixel keeps its alpha.
// p[0]: 1 / width, 1 / height, width, height.
@group(0) @binding(2) var smaa_picture: texture_2d<f32>;
@group(0) @binding(3) var smaa_blend_tex: texture_2d<f32>;

@fragment
fn smaa_blend(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(floor(in.position.xy));
    let last = vec2i(u.p[0].zw) - vec2i(1);
    let here = textureLoad(smaa_blend_tex, p, 0);
    let a = vec4f(textureLoad(smaa_blend_tex, vec2i(min(p.x + 1, last.x), p.y), 0).a,
                  textureLoad(smaa_blend_tex, vec2i(p.x, min(p.y + 1, last.y)), 0).g, here.z, here.x);
    let own = textureLoad(smaa_picture, p, 0);
    if (dot(a, vec4f(1.0)) < 1e-5) {
        return own;
    }
    let rt = u.p[0];
    let texcoord = in.position.xy * rt.xy;
    let h = max(a.x, a.z) > max(a.y, a.w);
    let blending_offset = select(vec4f(0.0, a.y, 0.0, a.w), vec4f(a.x, 0.0, a.z, 0.0), h);
    var blending_weight = select(a.yw, a.xz, h);
    blending_weight /= dot(blending_weight, vec2f(1.0));
    let coord = blending_offset * vec4f(rt.xy, -rt.xy) + texcoord.xyxy;
    let color = blending_weight.x * textureSampleLevel(smaa_picture, linear_clamp, coord.xy, 0.0).rgb +
                blending_weight.y * textureSampleLevel(smaa_picture, linear_clamp, coord.zw, 0.0).rgb;
    return vec4f(color, own.a);
}

// ---- program taa_resolve
// The temporal anti-aliasing: the picture of the scene, which moves by a different fraction of a pixel
// at every picture, mixed with the history of the pictures before it, found where the surface was: by
// the motion output where a surface wrote depth, by the turn of the camera where none did. The
// history is first clipped to the spread of this picture's 3 x 3 neighbourhood (variance clipping in
// YCoCg, Salvi 2016), so that what moved, appeared or changed colour does not trail. Writes the new
// history: its colour, and in alpha how many pictures it holds.
// p[0]: width, height, the most pictures held, 1 when the history is dropped.
// p[1]: 1 when the camera's projection is known, the depth mapping k and c, the history's width.
// p[2], p[3]: the centre and a pixel's size at distance 1 of the camera now and of the one before.
// p[4] to p[6]: the rows of the matrix from the camera now to the world; p[7] to p[9]: the rows of the
//   matrix from the world to the camera before.
@group(0) @binding(2) var taa_current: texture_2d<f32>;
@group(0) @binding(3) var taa_history: texture_2d<f32>;
@group(0) @binding(4) var taa_motion: texture_2d<f32>;
@group(0) @binding(5) var taa_depth: texture_2d<f32>;

fn rgb_to_ycocg(c: vec3f) -> vec3f {
    return vec3f(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

fn ycocg_to_rgb(c: vec3f) -> vec3f {
    return vec3f(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// The history at a point, through a Catmull-Rom filter of five bilinear taps (Jimenez 2016), which
// keeps it sharp where a bilinear tap would soften it at every picture.
fn taa_history_at(pos: vec2f) -> vec3f {
    let size = vec2f(textureDimensions(taa_history));
    let centre = floor(pos - 0.5) + 0.5;
    let f = pos - centre;
    let w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    let w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    let w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    let w3 = f * f * (-0.5 + 0.5 * f);
    let w12 = w1 + w2;
    let c0 = (centre - 1.0) / size;
    let c12 = (centre + w2 / w12) / size;
    let c3 = (centre + 2.0) / size;
    var sum = textureSampleLevel(taa_history, linear_clamp, vec2f(c12.x, c0.y), 0.0).rgb * (w12.x * w0.y);
    sum += textureSampleLevel(taa_history, linear_clamp, vec2f(c0.x, c12.y), 0.0).rgb * (w0.x * w12.y);
    sum += textureSampleLevel(taa_history, linear_clamp, vec2f(c12.x, c12.y), 0.0).rgb * (w12.x * w12.y);
    sum += textureSampleLevel(taa_history, linear_clamp, vec2f(c3.x, c12.y), 0.0).rgb * (w3.x * w12.y);
    sum += textureSampleLevel(taa_history, linear_clamp, vec2f(c12.x, c3.y), 0.0).rgb * (w12.x * w3.y);
    let total = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(sum / total, vec3f(0.0));
}

// A point clipped to a box towards the box's centre.
fn clip_to_box(p: vec3f, low: vec3f, high: vec3f) -> vec3f {
    let centre = 0.5 * (high + low);
    let extent = 0.5 * (high - low) + vec3f(1e-5);
    let v = p - centre;
    let units = abs(v / extent);
    let most = max(units.x, max(units.y, units.z));
    return select(p, centre + v / most, most > 1.0);
}

@fragment
fn taa_resolve(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(floor(in.position.xy));
    let last = vec2i(textureDimensions(taa_current)) - vec2i(1);
    let current = max(textureLoad(taa_current, q, 0).rgb, vec3f(0.0));
    if (u.p[0].w > 0.5) {
        return vec4f(current, 1.0);
    }
    var m1 = vec3f(0.0);
    var m2 = vec3f(0.0);
    for (var y = -1; y <= 1; y++) {
        for (var x = -1; x <= 1; x++) {
            let c = rgb_to_ycocg(max(textureLoad(taa_current, clamp(q + vec2i(x, y), vec2i(0), last), 0).rgb, vec3f(0.0)));
            m1 += c;
            m2 += c * c;
        }
    }
    let mean = m1 / 9.0;
    let sigma = sqrt(max(m2 / 9.0 - mean * mean, vec3f(0.0)));
    var before = in.position.xy + textureLoad(taa_motion, q, 0).xy;
    let stored = textureLoad(taa_depth, q, 0).r;
    if (u.p[1].x > 0.5 && view_distance(stored, u.p[1].y, u.p[1].z) <= 0.0) {
        // No surface wrote depth here: the direction alone, turned from the camera now to the one
        // before.
        let d = vec3f((in.position.x - u.p[2].x) * u.p[2].z, -(in.position.y - u.p[2].y) * u.p[2].w, -1.0);
        let w = vec3f(dot(u.p[4].xyz, d), dot(u.p[5].xyz, d), dot(u.p[6].xyz, d));
        let b = vec3f(dot(u.p[7].xyz, w), dot(u.p[8].xyz, w), dot(u.p[9].xyz, w));
        if (-b.z <= 0.0) {
            return vec4f(current, 1.0);
        }
        before = vec2f(b.x / (u.p[3].z * -b.z) + u.p[3].x, -b.y / (u.p[3].w * -b.z) + u.p[3].y);
    }
    let size = vec2f(textureDimensions(taa_history));
    if (any(before < vec2f(0.0)) || any(before >= size)) {
        return vec4f(current, 1.0);
    }
    let count = min(textureLoad(taa_history, vec2i(before), 0).a + 1.0, u.p[0].z);
    let old = rgb_to_ycocg(taa_history_at(before));
    let held = ycocg_to_rgb(clip_to_box(old, mean - sigma, mean + sigma));
    return vec4f(mix(held, current, 1.0 / count), count);
}

// ---- program taa_apply
// The history of the temporal anti-aliasing written into the game target, sharpened by the level's
// share of its difference from its four neighbours' mean (against the softening of the mix), with
// the alpha the picture had.
// p[0].x: the sharpening.
@group(0) @binding(2) var taa_result: texture_2d<f32>;
@group(0) @binding(3) var taa_picture: texture_2d<f32>;

@fragment
fn taa_apply(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(floor(in.position.xy));
    let last = vec2i(textureDimensions(taa_result)) - vec2i(1);
    let c = textureLoad(taa_result, q, 0).rgb;
    let around = textureLoad(taa_result, clamp(q + vec2i(-1, 0), vec2i(0), last), 0).rgb +
                 textureLoad(taa_result, clamp(q + vec2i(1, 0), vec2i(0), last), 0).rgb +
                 textureLoad(taa_result, clamp(q + vec2i(0, -1), vec2i(0), last), 0).rgb +
                 textureLoad(taa_result, clamp(q + vec2i(0, 1), vec2i(0), last), 0).rgb;
    let raw_sharp = c + u.p[0].x * (c - around * 0.25);
    let sharp = select(clamp(raw_sharp, vec3f(0.0), vec3f(1.0)), max(raw_sharp, vec3f(0.0)), u.p[0].y > 0.5);
    return vec4f(sharp, textureLoad(taa_picture, q, 0).a);
}

// ---- program copy_format
// Copies a texture into a target of another color format (e.g. RGBA16F to RGBA8), clamping to [0, 1].
@group(0) @binding(2) var copy_source: texture_2d<f32>;

@fragment
fn copy_format(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(floor(in.position.xy));
    let last = vec2i(textureDimensions(copy_source)) - vec2i(1);
    return clamp(textureLoad(copy_source, clamp(p, vec2i(0), last), 0), vec4f(0.0), vec4f(1.0));
}

// ---- program tonemap
// Maps the HDR RGBA16F target (extended sRGB working space, values >= 0, highlights > 1) into
// display sRGB [0, 1] (SDR) or extended sRGB preserving HDR headroom up to hdr_peak (HDR scRGB
// displays) using AgX (mode 1) or ACES (mode 2), preserving alpha.
// p[0].x: tone mapping mode (1 = AgX, 2 = ACES), p[0].y: 1 leaves the colours AgX keeps alone,
// p[0].z: hdr_peak ratio (<= 1.01: SDR [0, 1]; > 1.01: display peak / paper white in linear light).
@group(0) @binding(2) var tonemap_source: texture_2d<f32>;

fn linear_to_srgb_ext(c: vec3f) -> vec3f {
    let x = max(c, vec3f(0.0));
    return select(1.055 * pow(x, vec3f(1.0 / 2.4)) - vec3f(0.055), x * 12.92, x <= vec3f(0.0031308));
}

fn tonemap_agx(color: vec3f, peak: f32) -> vec3f {
    // Troy Sobotka's AgX inset / outset matrices (column-major) for hue-preserving highlight
    // desaturation, paired with a C1-continuous highlight shoulder starting at 0.65 linear:
    // shadows, midtones, skin tones, and bright SDR whites stay faithful to the original art
    // (no grey washout on bright white scenes) while HDR highlights roll smoothly up to peak.
    const agx_mat = mat3x3f(
        vec3f(0.842479062253094, 0.0423282422610123, 0.0423756549057051),
        vec3f(0.0784335999999992, 0.878468636469772, 0.0784336),
        vec3f(0.0792237451477643, 0.0791661274605434, 0.879142973793104),
    );
    const agx_mat_inv = mat3x3f(
        vec3f(1.19687900512017, -0.0528968517574562, -0.0529716355144438),
        vec3f(-0.0980208811401368, 1.15190312990417, -0.0980434501171241),
        vec3f(-0.0990297440797205, -0.0989611768448433, 1.15107367264116),
    );
    const start: f32 = 0.65;
    let d = max(peak - start, 1e-4);
    let inset = max(agx_mat * max(color, vec3f(0.0)), vec3f(0.0));
    let compressed = select(inset, vec3f(peak) - vec3f(d * d) / (inset + vec3f(d - start)), inset > vec3f(start));
    return clamp(agx_mat_inv * compressed, vec3f(0.0), vec3f(peak));
}

fn tonemap_aces(color: vec3f, peak: f32) -> vec3f {
    // ACES AP1 primaries with a subtle filmic toe for richer shadow contrast and a C1-continuous
    // highlight shoulder starting at 0.58 linear so SDR whites remain crisp while HDR lights roll
    // off cleanly toward peak with ACES's warm highlight chroma.
    const aces_input = mat3x3f(
        vec3f(0.59719, 0.07600, 0.02840),
        vec3f(0.35458, 0.90834, 0.13383),
        vec3f(0.04823, 0.01566, 0.83777),
    );
    const aces_output = mat3x3f(
        vec3f(1.60475, -0.10208, -0.00327),
        vec3f(-0.53108, 1.10813, -0.07276),
        vec3f(-0.07367, -0.00605, 1.07602),
    );
    const toe_pivot: f32 = 0.22;
    const start: f32 = 0.58;
    let d = max(peak - start, 1e-4);
    let raw = max(aces_input * max(color, vec3f(0.0)), vec3f(0.0));
    var shaped = raw;
    if (any(raw < vec3f(toe_pivot))) {
        let toe = vec3f(toe_pivot) * pow(max(raw / toe_pivot, vec3f(0.0)), vec3f(1.10));
        shaped = select(raw, toe, raw < vec3f(toe_pivot));
    }
    let mapped = select(shaped, vec3f(peak) - vec3f(d * d) / (shaped + vec3f(d - start)), shaped > vec3f(start));
    return clamp(aces_output * mapped, vec3f(0.0), vec3f(peak));
}

@fragment
fn tonemap(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(floor(in.position.xy));
    let last = vec2i(textureDimensions(tonemap_source)) - vec2i(1);
    let own = textureLoad(tonemap_source, clamp(p, vec2i(0), last), 0);
    let safe_rgb = select(vec3f(0.0), min(own.rgb, vec3f(65504.0)), own.rgb > vec3f(0.0));
    let out_a = select(0.0, clamp(own.a, 0.0, 1.0), own.a > 0.0);
    // Below the start of its shoulder (0.65 in linear light, 0.826 here) AgX changes nothing: its two matrices undo
    // each other.
    if (u.p[0].y > 0.5 && max(safe_rgb.r, max(safe_rgb.g, safe_rgb.b)) <= 0.826) {
        return vec4f(safe_rgb, out_a);
    }
    let linear_in = min(srgb_to_linear(safe_rgb), vec3f(65504.0));
    let hdr_peak = u.p[0].z;
    let peak = select(1.0, hdr_peak, hdr_peak > 1.01);
    var mapped = min(linear_in, vec3f(peak));
    if (u.p[0].x > 1.5) {
        mapped = tonemap_aces(linear_in, peak);
    } else if (u.p[0].x > 0.5) {
        mapped = tonemap_agx(linear_in, peak);
    }
    let srgb_out = linear_to_srgb_ext(mapped);
    return vec4f(srgb_out, out_a);
}

// ---- program occlusion_light_main
// The search of occlusion_main for phones: half of the texels each picture, packed into a texture of half the width.
// Texel (x, y) of it is texel (2 x + ((y + phase) & 1), y) of the level. The surface's plane comes straight from the
// slopes of 1/z, and there are two levels of the depth. Parameters as occlusion_main; p[5].z: the phase, 0 or 1.
@group(0) @binding(2) var level0: texture_2d<f32>;
@group(0) @binding(3) var level1: texture_2d<f32>;

struct LightSearch {
    h: vec2f,
    p: vec3f,
    v: vec3f,
    n: vec3f,
    base: f32,
    side: f32,
    lean: f32,
    texel: f32,
    inv_k: f32,
    size: vec2f,
}

fn light_point(h: vec2f, z: f32) -> vec3f {
    let t = h * u.p[5].y;
    return vec3f((t.x - u.p[0].x) * u.p[0].z * z, -(t.y - u.p[0].y) * u.p[0].w * z, -z);
}

// The angle of a cosine to within a hundredth or two, a small part of a sector.
fn light_acos(x: f32) -> f32 {
    let a = min(abs(x), 1.0);
    let r = (1.5707963 - 0.156583 * a) * sqrt(1.0 - a);
    return select(PI - r, r, x >= 0.0);
}

// 1 / distance of a texel, 0 for none.
fn light_inverse(c: vec2i, dims: vec2i) -> f32 {
    if (c.x < 0 || c.y < 0 || c.x >= dims.x || c.y >= dims.y) {
        return 0.0;
    }
    let t = textureLoad(level0, c, 0);
    let z = t.x + t.z;
    return select(0.0, 1.0 / max(z, 1e-6), z > 0.0);
}

// The slope of 1/z along an axis, which is constant on a flat surface: over two texels each way where they lie on one
// plane with the middle, or else toward the side whose two texels foretell the middle better.
fn light_slope(iz: f32, m1: f32, p1: f32, m2: f32, p2: f32, tol: f32) -> f32 {
    if (m2 > 0.0 && p2 > 0.0 && abs(0.5 * (m2 + p2) - iz) <= tol) {
        return (p2 - m2) * 0.25;
    }
    let em = select(1e9, abs(select(m1, 2.0 * m1 - m2, m2 > 0.0) - iz), m1 > 0.0);
    let ep = select(1e9, abs(select(p1, 2.0 * p1 - p2, p2 > 0.0) - iz), p1 > 0.0);
    return select(p1 - iz, iz - m1, em < ep);
}

fn light_radius(radius: f32, z: f32, largest: f32) -> vec3f {
    let r = vec2f(radius / (u.p[0].z * z), radius / (u.p[0].w * z)) / u.p[5].y;
    let f = min(1.0, largest / max(r.x, r.y));
    return vec3f(r * f, radius * f);
}

fn light_hidden(s: LightSearch, offset: vec2f, reach: f32, fade_from: f32, thickness: f32, lit_hides: bool) -> u32 {
    let at = s.h + offset;
    if (at.x < 0.0 || at.y < 0.0 || at.x >= s.size.x || at.y >= s.size.y) {
        return 0u;
    }
    var t: vec4f;
    var level_guard = 2.0;
    if (dot(offset, offset) < 64.0) {
        t = textureLoad(level0, vec2i(at), 0);
    } else {
        t = textureLoad(level1, vec2i(at * 0.5), 0);
        level_guard = 3.0 + 2.0 * s.lean;
    }
    let z = t.x + t.z;
    if (z <= 0.0 || (!lit_hides && t.y > 0.75)) {
        return 0u;
    }
    let delta = light_point(at, z) - s.p;
    let d2 = dot(delta, delta);
    if (d2 > reach * reach || d2 < 1e-10 ||
        dot(delta, s.n) < z * (s.texel * level_guard + 2.0 * z * s.inv_k)) {
        return 0u;
    }
    let inv = inverseSqrt(d2);
    let near_by = 1.0 - smoothstep(reach * fade_from, reach, d2 * inv);
    let dv = dot(delta, s.v);
    let front = light_acos(dv * inv);
    let back = light_acos((dv - thickness) *
                          inverseSqrt(max(d2 - 2.0 * thickness * dv + thickness * thickness, 1e-10)));
    let b = clamp((s.side * back - s.base) / PI, 0.0625, 0.9375);
    let a = mix(b, clamp((s.side * front - s.base) / PI, 0.0625, 0.9375), near_by);
    let first = u32(floor(min(a, b) * 32.0 + 0.1));
    let last = u32(ceil(max(a, b) * 32.0 - 0.1));
    if (last <= first) {
        return 0u;
    }
    return ((1u << (last - first)) - 1u) << first;
}

@fragment
fn occlusion_light_main(in: ImageOut) -> @location(0) vec4f {
    let packed = vec2i(in.position.xy);
    let q = vec2i(packed.x * 2 + ((packed.y + i32(u.p[5].z)) & 1), packed.y);
    let dims = vec2i(textureDimensions(level0));
    if (q.x >= dims.x) {
        return vec4f(1.0, 0.0, 0.0, 0.0);
    }
    let here = textureLoad(level0, q, 0);
    let z = here.x + here.z;
    let h = vec2f(q) + 0.5;
    if (z <= 0.0 || h.x < u.p[2].x || h.y < u.p[2].y || h.x > u.p[2].z || h.y > u.p[2].w) {
        return vec4f(1.0, z, 0.0, 0.0);
    }
    let small = light_radius(u.p[1].x, z, u.p[1].z);
    let small_longest = max(small.x, small.y);
    if (small_longest < 1.0) {
        return vec4f(1.0, z, 0.0, 0.0);
    }
    let l1 = light_inverse(q - vec2i(1, 0), dims);
    let r1 = light_inverse(q + vec2i(1, 0), dims);
    let u1 = light_inverse(q - vec2i(0, 1), dims);
    let d1 = light_inverse(q + vec2i(0, 1), dims);
    if ((l1 <= 0.0 && r1 <= 0.0) || (u1 <= 0.0 && d1 <= 0.0)) {
        return vec4f(1.0, z, 0.0, 0.0);
    }
    let iz = 1.0 / z;
    let inv_k = select(0.0, 1.0 / max(u.p[5].x, 1e-6), u.p[5].x > 0.0);
    let tol = max(2.2 * inv_k, 0.002 * iz);
    let sx = light_slope(iz, l1, r1, light_inverse(q - vec2i(2, 0), dims), light_inverse(q + vec2i(2, 0), dims), tol);
    let sy = light_slope(iz, u1, d1, light_inverse(q - vec2i(0, 2), dims), light_inverse(q + vec2i(0, 2), dims), tol);
    let p = light_point(h, z);
    // The plane n . P = constant has 1/z linear on the screen, which gives n from the two slopes; it faces the camera.
    let nx = -sx / (u.p[5].y * u.p[0].z);
    let ny = sy / (u.p[5].y * u.p[0].w);
    let n = normalize(vec3f(nx, ny, iz + (nx * p.x + ny * p.y) * iz));
    let v = normalize(-p);
    let large = light_radius(u.p[4].x, z, u.p[4].z);
    let large_longest = max(large.x, large.y);
    let use_large = large_longest > small_longest * 1.25;
    let inner = small_longest / max(large_longest, 1.0);
    let painted = here.y < 0.75;
    let fade = select(smoothstep(1.0 / 12.0, 0.25, small.z / u.p[1].x), 1.0, painted);
    let noise_slice = fract(gradient_noise(h) + u.p[1].w * 0.61803399);
    let noise_step = fract(gradient_noise(h + vec2f(17.0, 23.0)) + u.p[1].w * 0.75487767);
    var s: LightSearch;
    s.h = h;
    s.p = p;
    s.v = v;
    s.n = n;
    s.lean = sqrt(max(1.0 - n.z * n.z, 0.0)) * 0.5;
    s.texel = u.p[5].y * max(u.p[0].z, u.p[0].w);
    s.inv_k = inv_k;
    s.size = vec2f(dims);
    let phi = noise_slice * (PI * 0.5);
    let turn = vec2f(cos(phi), sin(phi));
    var open_small = 0.0;
    var open_large = 0.0;
    for (var slice = 0; slice < 2; slice = slice + 1) {
        let omega = select(vec2f(-turn.y, turn.x), turn, slice == 0);
        let direction = vec3f(omega.x, -omega.y, 0.0);
        let ortho = direction - dot(direction, v) * v;
        let axis = normalize(cross(direction, v));
        let projected = n - axis * dot(n, axis);
        let len = max(length(projected), 1e-4);
        s.base = sign(dot(ortho, projected)) * light_acos(dot(projected, v) / len) - PI * 0.5;
        var mask = 0u;
        var mask_large = 0u;
        for (var side = 0; side < 2; side = side + 1) {
            s.side = select(-1.0, 1.0, side == 0);
            let jitter = fract(noise_step + f32(side) * 0.5);
            for (var t = 0; t < 3; t = t + 1) {
                let w = (f32(t) + jitter) * (1.0 / 3.0);
                mask |= light_hidden(s, omega * small.xy * (max(w * w, 1.0 / small_longest) * s.side), small.z, 0.6,
                                     small.z * u.p[1].y, true);
                if (use_large) {
                    mask_large |= light_hidden(s, omega * large.xy * (mix(inner, 1.0, w * sqrt(w)) * s.side), large.z,
                                               0.4, large.z * u.p[4].y, false);
                }
            }
        }
        open_small += 1.0 - f32(countOneBits(mask & 0x3FFFFFFCu)) * (1.0 / 28.0);
        open_large += 1.0 - f32(countOneBits((mask | mask_large) & 0x3FFFFFFCu)) * (1.0 / 28.0);
    }
    let visible = select(open_small, open_large, use_large) * 0.5;
    return vec4f(mix(1.0, visible, fade), z, 0.0, 0.0);
}

// ---- program occlusion_light_resolve
// occlusion_resolve on the packed half: a texel searched in this picture is filtered with its four diagonal
// neighbours, one that was not with the four beside it (all of them were), and joins the history at half the weight.
// p[0]: the history's limit, 1 on a cut, d, the phase; p[1] to p[8] as occlusion_resolve.
@group(0) @binding(2) var raw: texture_2d<f32>;
@group(0) @binding(3) var half_depth: texture_2d<f32>;
@group(0) @binding(4) var history: texture_2d<f32>;

@fragment
fn occlusion_light_resolve(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let level = textureLoad(half_depth, q, 0);
    let z = level.x + level.z;
    if (z <= 0.0) {
        return vec4f(1.0, 0.0, 0.0, 0.0);
    }
    let dims = vec2i(textureDimensions(half_depth));
    let own = ((q.x + q.y + i32(u.p[0].w)) & 1) == 0;
    let inv_range = 1.0 / (0.03 * z);
    var support = 0.0; // the best weight: none of a texel alone on its surface that this picture did not search
    var sum = 0.0;
    var sum2 = 0.0;
    var weights = 0.0;
    var low = 1.0;
    var high = 0.0;
    if (own) {
        let c = textureLoad(raw, vec2i(q.x >> 1u, q.y), 0).r;
        sum = c;
        sum2 = c * c;
        weights = 1.0;
        low = c;
        high = c;
        support = 1.0;
    }
    for (var i = 0; i < 4; i = i + 1) {
        let one = select(-1, 1, (i & 1) == 1);
        let c = q + select(select(vec2i(0, one), vec2i(one, 0), i < 2), vec2i(one, select(-1, 1, i >= 2)), own);
        if (c.x < 0 || c.y < 0 || c.x >= dims.x || c.y >= dims.y) {
            continue;
        }
        let s = textureLoad(raw, vec2i(c.x >> 1u, c.y), 0).rg;
        if (s.y <= 0.0) {
            continue;
        }
        let w = 0.6 * exp(-abs(s.y - z) * inv_range);
        sum += s.x * w;
        sum2 += s.x * s.x * w;
        weights += w;
        support = max(support, w);
        if (w > 0.3) {
            low = min(low, s.x);
            high = max(high, s.x);
        }
    }
    // Neighbours of other surfaces only say nothing about this one.
    let alone = support <= 0.3;
    let inv_weights = 1.0 / max(weights, 1e-6);
    let now = select(1.0, sum * inv_weights, !alone);
    low = min(low, now);
    high = max(high, now);
    let sigma = select(0.0, sqrt(max(sum2 * inv_weights - now * now, 0.0)), weights > 0.0);
    var result = now;
    var count = 1.0;
    if (u.p[0].y < 0.5) {
        let full = (vec2f(q) + 0.5) * u.p[0].z;
        let c = vec4f((full.x - u.p[1].x) * u.p[1].z * z, -(full.y - u.p[1].y) * u.p[1].w * z, -z, 1.0);
        let w = vec4f(dot(u.p[3], c), dot(u.p[4], c), dot(u.p[5], c), 1.0);
        let b = vec3f(dot(u.p[6], w), dot(u.p[7], w), dot(u.p[8], w));
        let zb = -b.z;
        let before = vec2f(b.x / (u.p[2].z * zb) + u.p[2].x, -b.y / (u.p[2].w * zb) + u.p[2].y) / u.p[0].z;
        if (zb > 0.0 && before.x >= 0.0 && before.y >= 0.0 && before.x < f32(dims.x) && before.y < f32(dims.y)) {
            let ph = before - vec2f(0.5);
            let base = vec2i(floor(ph));
            let fr = ph - vec2f(base);
            var h_vis = 0.0;
            var h_cnt = 0.0;
            var h_w = 0.0;
            for (var i = 0; i < 4; i = i + 1) {
                let o = vec2i(i & 1, i >> 1u);
                let hc = base + o;
                if (hc.x < 0 || hc.y < 0 || hc.x >= dims.x || hc.y >= dims.y) {
                    continue;
                }
                let tap = textureLoad(history, hc, 0);
                if (tap.a > 0.0 && abs(tap.g - zb) < 0.02 * zb && abs(tap.b - level.y) < 0.25) {
                    let bw = select(1.0 - fr.x, fr.x, o.x == 1) * select(1.0 - fr.y, fr.y, o.y == 1);
                    h_vis += tap.r * bw;
                    h_cnt += tap.a * bw;
                    h_w += bw;
                }
            }
            if (h_w > 0.25 && alone) {
                // What the pictures before found stays as it is until the next one searches the texel itself.
                result = h_vis / h_w;
                count = h_cnt / h_w;
            } else if (h_w > 0.25) {
                let share = select(0.5, 1.0, own);
                count = min(h_cnt / h_w + share, mix(1.0, u.p[0].x, h_w));
                let band = max(2.5 * sigma, 0.06);
                let held = clamp(h_vis / h_w, max(low - 0.04, now - band), min(high + 0.04, now + band));
                result = mix(held, now, min(share / count, 1.0));
            }
        }
    }
    return vec4f(result, z, level.y, count);
}

// ---- program occlusion_light_apply
// occlusion_apply for phones: one filtered read of the factor and one gather of the distances where the four texels
// lie on the pixel's own surface; the weighted four of occlusion_apply only at edges. p[0]: k, c, the dither, d.
@group(0) @binding(2) var factor: texture_2d<f32>;
@group(0) @binding(3) var factor_depth: texture_2d<f32>;
@group(0) @binding(4) var target_depth: texture_2d<f32>;
@group(0) @binding(5) var target_base: texture_2d<f32>;

@fragment
fn occlusion_light_apply(in: ImageOut) -> @location(0) vec4f {
    let size = vec2f(textureDimensions(factor));
    // With d = 3 every third pixel lies on a texel's centre: moved a little, so that the gather takes the same four.
    let h = in.position.xy / u.p[0].w - 0.5 + 1.0 / 128.0;
    let uv = (h + 0.5) / size;
    let smooth_f = textureSampleLevel(factor, linear_clamp, uv, 0.0);
    if (all(smooth_f.rgb >= vec3f(0.998))) {
        discard;
    }
    let p = vec2i(in.position.xy);
    if (textureLoad(target_base, p, 0).a < 0.25) {
        discard;
    }
    let z = view_distance(textureLoad(target_depth, p, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        discard;
    }
    // The gather's order: (0, 1), (1, 1), (1, 0), (0, 0).
    let gap = abs(textureGather(1, factor_depth, linear_clamp, uv) - vec4f(z));
    var f = smooth_f;
    if (any(gap > vec4f(0.01 * z))) {
        let base = vec2i(floor(h));
        let last = vec2i(size) - vec2i(1);
        let t = h - floor(h);
        let f0 = textureLoad(factor, clamp(base + vec2i(0, 1), vec2i(0), last), 0);
        let f1 = textureLoad(factor, clamp(base + vec2i(1, 1), vec2i(0), last), 0);
        let f2 = textureLoad(factor, clamp(base + vec2i(1, 0), vec2i(0), last), 0);
        let f3 = textureLoad(factor, clamp(base, vec2i(0), last), 0);
        let w = (vec4f((1.0 - t.x) * t.y, t.x * t.y, t.x * (1.0 - t.y), (1.0 - t.x) * (1.0 - t.y)) + 1e-3) *
                exp2(-gap * (1.44269504 / (0.02 * z)));
        let total = w.x + w.y + w.z + w.w;
        if (total > 1e-4) {
            f = (f0 * w.x + f1 * w.y + f2 * w.z + f3 * w.w) / total;
        } else {
            let least = min(min(gap.x, gap.y), min(gap.z, gap.w));
            f = select(select(select(f3, f2, gap.z == least), f1, gap.y == least), f0, gap.x == least);
        }
    }
    var rgb = f.rgb;
    if (u.p[0].z > 0.5) {
        let n = (gradient_noise(in.position.xy) - 0.5) / (255.0 * max(f.a, 0.02));
        rgb = clamp(rgb + vec3f(clamp(n, -0.05, 0.05)), vec3f(0.0), vec3f(1.0));
    }
    return vec4f(rgb, 1.0);
}
