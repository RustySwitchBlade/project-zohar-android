// The screen-space reflections (zr_reflect.cpp): the scene as the picture shows it, mirrored on the
// surfaces that the game draws with a reflection strip. Each program is a section of this file, from
// the line that names it (four dashes, the word program and its name, in a comment) to the next such
// line, placed after the part before the first of them, which every program shares. The device draws
// each as an image pass (zr_gpu_image_pass): a full-screen triangle, the parameters at binding 0, a
// linear sampler at 1 and the inputs from binding 2 on.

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

// Interleaved gradient noise (Jimenez 2014): 0 to 1, different from the neighbours' in every
// direction.
fn gradient_noise(p: vec2f) -> f32 {
    return fract(52.9829189 * fract(dot(floor(p), vec2f(0.06711056, 0.00583715))));
}

// Decodes the surface class (true = lit character/object, false = painted scenery) and physical
// roughness (0 = mirror/classic, 1 = rough) packed into ZR_GPU_OUTPUT_REFLECT's green channel:
// scenery encodes 0.50 - 0.45 * r in [0.05, 0.50], objects encode 1.00 - 0.45 * r in [0.55, 1.00].
fn reflect_is_lit(g: f32) -> bool {
    return g > 0.51;
}

fn reflect_roughness(g: f32) -> f32 {
    if (g <= 0.01) {
        return 0.0;
    }
    let top = select(0.50, 1.00, g > 0.51);
    return clamp((top - g) / 0.45, 0.0, 1.0);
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

// The point of the camera's space (x right, y up, looking along -z) that a pixel of the target at
// distance z along the view shows: the projection's centre in centre.xy and the size of a pixel at
// distance 1 along x and y in centre.zw.
fn camera_point(pixel: vec2f, z: f32, centre: vec4f) -> vec3f {
    return vec3f((pixel.x - centre.x) * centre.z * z, -(pixel.y - centre.y) * centre.w * z, -z);
}

// The pixel of the target where a point of the camera's space is drawn (z below 0).
fn screen_point(c: vec3f, centre: vec4f) -> vec2f {
    let z = -c.z;
    return vec2f(c.x / (centre.z * z) + centre.x, -c.y / (centre.w * z) + centre.y);
}

// The distance along the view of the surface at a pixel of depth_tex, 0 where none.
fn depth_at_tex(depth_tex: texture_2d<f32>, pixel: vec2f, k: f32, c_off: f32) -> f32 {
    let size = vec2i(textureDimensions(depth_tex)) - vec2i(1);
    let p = clamp(vec2i(floor(pixel)), vec2i(0), size);
    return view_distance(textureLoad(depth_tex, p, 0).r, k, c_off);
}

// The normal of the surface at a pixel in camera space, from the depth around it: the plane through
// the point and its neighbours across and down, each taken on the side whose depth lies nearer the
// point's, so that a neighbour beyond the surface's edge is not taken. Facing the camera.
fn depth_normal_from(depth_tex: texture_2d<f32>, k: f32, c_off: f32, centre: vec4f,
                     pixel: vec2i, z: f32) -> vec3f {
    let at = vec2f(pixel) + 0.5;
    let c = camera_point(at, z, centre);
    let zl = depth_at_tex(depth_tex, at - vec2f(1.0, 0.0), k, c_off);
    let zr = depth_at_tex(depth_tex, at + vec2f(1.0, 0.0), k, c_off);
    let zu = depth_at_tex(depth_tex, at - vec2f(0.0, 1.0), k, c_off);
    let zd = depth_at_tex(depth_tex, at + vec2f(0.0, 1.0), k, c_off);
    var dx = camera_point(at + vec2f(1.0, 0.0), zr, centre) - c;
    if (zr <= 0.0 || (zl > 0.0 && abs(zl - z) < abs(zr - z))) {
        dx = c - camera_point(at - vec2f(1.0, 0.0), zl, centre);
    }
    var dy = camera_point(at + vec2f(0.0, 1.0), zd, centre) - c;
    if (zd <= 0.0 || (zu > 0.0 && abs(zu - z) < abs(zd - z))) {
        dy = c - camera_point(at - vec2f(0.0, 1.0), zu, centre);
    }
    var n = cross(dy, dx);
    let square = dot(n, n);
    if (!(square > 1e-20)) {
        return vec3f(0.0);
    }
    n = n * inverseSqrt(square);
    return select(n, -n, dot(n, c) > 0.0);
}

// Picks the same corner of the step x step cell that reflect_trace traced from (highest reflect.r).
fn reflect_best_pixel(reflect_tex: texture_2d<f32>, q: vec2i, step: i32, full: vec2i) -> vec2i {
    var best = min(q * step, full);
    var share = 0.0;
    for (var i = 0; i < 4; i = i + 1) {
        let p = min(q * step + vec2i(i & 1, i >> 1) * (step - 1), full);
        let s = textureLoad(reflect_tex, p, 0).r;
        if (s > share) {
            share = s;
            best = p;
        }
    }
    return best;
}

// Decodes a world-space normal from ZR_GPU_OUTPUT_NORMAL (xyz = unit normal, w = 1 if valid, 0 if none).
fn decode_world_normal(raw: vec4f) -> vec4f {
    if (raw.w > 0.0) {
        let dec = raw.xyz * 2.0 - 1.0;
        let sq = dot(dec, dec);
        if (sq > 1e-12) {
            return vec4f(dec * inverseSqrt(sq), 1.0);
        }
    }
    return vec4f(0.0);
}

// The filtered reduced-size reflection brought to a pixel of the target at distance z: colour in
// rgb, confidence in a. Respects half_rect bounds (min_q, max_q_excl) when non-empty and samples
// full-resolution depth at the same best corner of each step x step cell that reflect_trace used.
fn reflect_upsample(traced_tex: texture_2d<f32>, depth_tex: texture_2d<f32>, reflect_tex: texture_2d<f32>,
                    pos: vec2f, z: f32, k: f32, c_off: f32, step_f: f32, bounds: vec4f) -> vec4f {
    let size = vec2i(textureDimensions(traced_tex)) - vec2i(1);
    let full = vec2i(textureDimensions(depth_tex)) - vec2i(1);
    var min_q = vec2i(0);
    var max_q = size;
    if (bounds.z > bounds.x && bounds.w > bounds.y) {
        min_q = clamp(vec2i(bounds.xy), vec2i(0), size);
        max_q = clamp(vec2i(bounds.zw) - vec2i(1), min_q, size);
    }
    let step = i32(step_f);
    let h = (pos - 0.5 * step_f) / step_f;
    let base = vec2i(floor(h));
    let t = h - floor(h);
    let inv_sigma = 1.44269504 / (0.02 * z + 1e-4);
    var sum = vec4f(0.0);
    var weights = 0.0;
    for (var i = 0; i < 4; i = i + 1) {
        let o = vec2i(i & 1, i >> 1);
        let c = clamp(base + o, min_q, max_q);
        let r = textureLoad(traced_tex, c, 0);
        if (r.a < 0.0) {
            continue;
        }
        let best = reflect_best_pixel(reflect_tex, c, step, full);
        let d = view_distance(textureLoad(depth_tex, best, 0).r, k, c_off);
        let bilinear = select(1.0 - t.x, t.x, o.x == 1) * select(1.0 - t.y, t.y, o.y == 1);
        let w = (bilinear + 1e-3) * exp2(-abs(d - z) * inv_sigma);
        sum = sum + vec4f(r.rgb * r.a, r.a) * w;
        weights = weights + w;
    }
    var reflection = vec3f(0.0);
    var confidence = 0.0;
    if (weights > 1e-4) {
        confidence = sum.a / weights;
        reflection = select(vec3f(0.0), sum.rgb / sum.a, sum.a > 1e-4);
    }
    return vec4f(reflection, confidence);
}

// The finished pixel of reflect_apply* (replace / safe-screen path): debug views or safe screen
// composite with optional shadow attenuation and dither. Matches hardware SCREEN identically on
// [0, 1] (preventing HDR ADD over-brightening on lit surfaces) and clamps attenuation to >= 0 so
// HDR highlights (dst > 1) never subtract or turn negative.
fn reflect_composite(color: vec4f, reflection: vec3f, share: f32, strength: f32, confidence: f32,
                     shadow_keep: f32, view: f32, dither: f32, hdr: f32, pos: vec2f) -> vec4f {
    if (view > 0.5) {
        if (view < 1.5) {
            return vec4f(mix(color.rgb * 0.35, vec3f(1.0, 0.1, 0.1), clamp(share * 2.0, 0.25, 1.0)), color.a);
        }
        if (view < 2.5) {
            return vec4f(vec3f(confidence), color.a);
        }
        if (view > 3.5) {
            return vec4f(min(reflection, vec3f(1.0)), color.a);
        }
        return vec4f(reflection * confidence, color.a);
    }
    let amount = clamp(share * strength * confidence * shadow_keep, 0.0, 1.0);
    var src = select(clamp(reflection * amount, vec3f(0.0), vec3f(1.0)),
                     max(reflection * amount, vec3f(0.0)), hdr > 0.5);
    if (dither > 0.5) {
        src = max(src + vec3f((gradient_noise(pos) - 0.5) / 255.0), vec3f(0.0));
        if (hdr <= 0.5) {
            src = min(src, vec3f(1.0));
        }
    }
    let atten = max(vec3f(1.0) - max(color.rgb, vec3f(0.0)), vec3f(0.0));
    return vec4f(color.rgb + src * atten, color.a);
}

// The screen-blend contribution of reflect_apply_screen* on RGBA8 targets: clamped reflection times
// amount, with optional dither, blended by hardware ZR_GPU_IMAGE_SCREEN (src * (1 - dst) + dst,
// preserving dst.a).
fn reflect_screen(reflection: vec3f, share: f32, strength: f32, confidence: f32,
                  shadow_keep: f32, dither: f32, hdr: f32, pos: vec2f) -> vec4f {
    let amount = clamp(share * strength * confidence * shadow_keep, 0.0, 1.0);
    var rgb = select(clamp(reflection * amount, vec3f(0.0), vec3f(1.0)), max(reflection * amount, vec3f(0.0)), hdr > 0.5);
    if (dither > 0.5) {
        rgb = rgb + vec3f((gradient_noise(pos) - 0.5) / 255.0);
    }
    return vec4f(select(clamp(rgb, vec3f(0.0), vec3f(1.0)), max(rgb, vec3f(0.0)), hdr > 0.5), 0.0);
}

// 2 x 2 depth-aware bilateral sampling of the reduced ambient occlusion factor (occ) using its
// companion distance texture (occ_dist.g), matching occlusion_apply of picture.wgsl.
fn sample_occ_bilateral(occ: texture_2d<f32>, occ_dist: texture_2d<f32>, depth_tex: texture_2d<f32>,
                        pos: vec2f, z: f32, occ_d_param: f32) -> vec3f {
    let occ_dim = textureDimensions(occ);
    let size = vec2i(occ_dim) - vec2i(1);
    let cell = select(max(1.0, round(f32(textureDimensions(depth_tex).y) / f32(occ_dim.y))),
                      occ_d_param, occ_d_param > 1.5);
    let h = pos / cell - 0.5;
    let base = vec2i(floor(h));
    let t = h - vec2f(base);
    let inv_sigma = 1.44269504 / (0.02 * z + 1e-4);
    var sum = vec3f(0.0);
    var weights = 0.0;
    var nearest = vec3f(1.0);
    var nearest_gap = 1e30;
    for (var i = 0; i < 4; i = i + 1) {
        let o = vec2i(i & 1, i >> 1);
        let c = clamp(base + o, vec2i(0), size);
        let d = textureLoad(occ_dist, c, 0).g;
        let f = textureLoad(occ, c, 0).rgb;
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
    return select(nearest, sum / weights, weights > 1e-4);
}

// Equirectangular mapping for the 64 x 32 dynamic world-space ambient fallback probe.
const ENV_PI: f32 = 3.14159265;
const ENV_TWO_PI: f32 = 6.28318531;
const ENV_FALLBACK_WEIGHT: f32 = 0.55;

fn env_uv_from_dir(d: vec3f) -> vec2f {
    let u_coord = atan2(d.z, d.x) / ENV_TWO_PI + 0.5;
    let v_coord = acos(clamp(d.y, -1.0, 1.0)) / ENV_PI;
    return vec2f(clamp(u_coord, 0.5 / 64.0, 1.0 - 0.5 / 64.0),
                 clamp(v_coord, 0.5 / 32.0, 1.0 - 0.5 / 32.0));
}

fn env_dir_from_uv(uv: vec2f) -> vec3f {
    let phi = (uv.x - 0.5) * ENV_TWO_PI;
    let theta = uv.y * ENV_PI;
    let sin_t = sin(theta);
    return vec3f(sin_t * cos(phi), cos(theta), sin_t * sin(phi));
}

// Physically-based Lagarde specular occlusion (Frostbite 2014): attenuates reflections inside
// ambient-occluded crevices while staying identity (1.0) on unoccluded surfaces.
fn specular_occlusion(ndotv: f32, ao: f32, roughness: f32) -> f32 {
    return clamp(pow(max(ndotv + ao, 1e-4), exp2(-16.0 * roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
}

fn eval_spec_occ(ao_rgb: vec3f, depth_tex: texture_2d<f32>, k: f32, c_off: f32, centre: vec4f,
                 p: vec2i, z: f32, refl_g: f32) -> f32 {
    let ao = clamp(dot(ao_rgb, vec3f(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
    if (ao >= 0.999) {
        return 1.0;
    }
    let lit_surface = reflect_is_lit(refl_g);
    let packed_r = reflect_roughness(refl_g);
    let roughness = select(select(0.15, 0.30, lit_surface), packed_r, packed_r > 0.02);
    var ndotv = 0.5;
    if (centre.z > 0.0 && centre.w > 0.0) {
        let n_cam = depth_normal_from(depth_tex, k, c_off, centre, p, z);
        if (dot(n_cam, n_cam) > 0.0) {
            let v_cam = normalize(camera_point(vec2f(p) + 0.5, z, centre));
            ndotv = clamp(-dot(n_cam, v_cam), 0.0, 1.0);
        }
    }
    return specular_occlusion(ndotv, ao, roughness);
}

// ---- program cs_reflect_env
// Dynamic 64 x 32 equirectangular ambient fallback probe built from the current frame's picture
// and world normals: each 8 x 8 workgroup loads a stratified 8 x 8 grid of screen samples once
// into shared memory (each cell averaged over a 2 x 2 bilinear footprint) and integrates a smooth
// directional lobe for each texel's world-space direction.
// p[0]: the view's region in target pixels (x0, y0, x1, y1).
// p[1]: the view's centre and pixel size at distance 1 (cx, cy, px, py).
// p[2]: target width, height, unused, unused.
// p[3] to p[5]: the 3 rows of the camera-to-world rotation matrix.
@group(0) @binding(2) var env_picture: texture_2d<f32>;
@group(0) @binding(3) var env_normal: texture_2d<f32>;
@group(0) @binding(4) var out_env: texture_storage_2d<rgba16float, write>;

var<workgroup> env_col: array<vec3f, 64>;
var<workgroup> env_vdir: array<vec3f, 64>;
var<workgroup> env_norm: array<vec3f, 64>;

@compute @workgroup_size(8, 8, 1)
fn cs_reflect_env(@builtin(global_invocation_id) gid: vec3u,
                  @builtin(local_invocation_index) lidx: u32) {
    let region = u.p[0];
    let centre = u.p[1];
    let target_size = max(u.p[2].xy, vec2f(1.0));
    let inv_target = 1.0 / target_size;
    let gx = f32(lidx & 7u);
    let gy = f32(lidx >> 3u);
    let cell_w = (region.z - region.x) / 8.0;
    let cell_h = (region.w - region.y) / 8.0;
    let px = vec2f(region.x + (gx + 0.5) * cell_w, region.y + (gy + 0.5) * cell_h);
    let qoff = vec2f(cell_w * 0.25, cell_h * 0.25);
    var col = vec3f(0.0);
    col = col + max(textureSampleLevel(env_picture, linear_clamp, (px + vec2f(-qoff.x, -qoff.y)) * inv_target, 0.0).rgb, vec3f(0.0));
    col = col + max(textureSampleLevel(env_picture, linear_clamp, (px + vec2f( qoff.x, -qoff.y)) * inv_target, 0.0).rgb, vec3f(0.0));
    col = col + max(textureSampleLevel(env_picture, linear_clamp, (px + vec2f(-qoff.x,  qoff.y)) * inv_target, 0.0).rgb, vec3f(0.0));
    col = col + max(textureSampleLevel(env_picture, linear_clamp, (px + vec2f( qoff.x,  qoff.y)) * inv_target, 0.0).rgb, vec3f(0.0));
    col = min(col * 0.25, vec3f(4.0));
    let vc = normalize(vec3f((px.x - centre.x) * centre.z, -(px.y - centre.y) * centre.w, -1.0));
    let vw_raw = vec3f(dot(u.p[3].xyz, vc), dot(u.p[4].xyz, vc), dot(u.p[5].xyz, vc));
    let vw_sq = dot(vw_raw, vw_raw);
    let vw = select(vc, vw_raw * inverseSqrt(vw_sq), vw_sq > 1e-12);
    let norm_dim = vec2i(textureDimensions(env_normal)) - vec2i(1);
    let np = clamp(vec2i(floor(px)), vec2i(0), norm_dim);
    let raw_n = textureLoad(env_normal, np, 0);
    var wn = vec3f(0.0);
    if (raw_n.w > 0.0) {
        let dec = raw_n.xyz * 2.0 - 1.0;
        let sq = dot(dec, dec);
        if (sq > 1e-12) {
            wn = dec * inverseSqrt(sq);
        }
    }
    env_col[lidx] = col;
    env_vdir[lidx] = vw;
    env_norm[lidx] = wn;
    workgroupBarrier();

    let dim = textureDimensions(out_env);
    if (gid.x >= dim.x || gid.y >= dim.y) {
        return;
    }
    let uv = (vec2f(gid.xy) + 0.5) / vec2f(dim);
    let dir = env_dir_from_uv(uv);
    var sum = vec3f(0.0);
    var wsum = 0.0;
    for (var i = 0u; i < 64u; i = i + 1u) {
        let align_v = max(dot(dir, env_vdir[i]), 0.0);
        let w_front = align_v * align_v * align_v;
        let align_n = max(dot(dir, -env_norm[i]), 0.0);
        let w = w_front + 0.12 * align_n * align_n + 0.04;
        sum = sum + env_col[i] * w;
        wsum = wsum + w;
    }
    let out_col = select(vec3f(0.0), sum / wsum, wsum > 1e-5);
    textureStore(out_env, vec2i(gid.xy), vec4f(out_col, 1.0));
}

// ---- program reflect_trace
// The reflection of each half-size pixel of a mirroring surface: of each 2 x 2 pixels of the target,
// the one whose surface mirrors most (the reflect output) reads its surface normal from the normal
// output (smoothed over nearby reflective pixels on the same plane, falling back to the depth plane
// when none is written), sends a ray from a slightly offset origin along the mirrored view direction
// across the screen in even steps of the picture, perspective kept, until it passes behind a surface
// by less than the thickness of a surface; the crossing is then found by halving. A ray that reaches
// a surface's back, a coplanar self-hit, leaves the view or finds nothing is a miss. The colour of
// the picture where the ray ends, spread a little by the length of the ray (a polished surface is not
// a perfect mirror), and the confidence: 1 for a clean hit, fading toward the edges of the view,
// toward the end of the ray's reach and for rays that turn back toward the camera. Alpha is -1 where
// no surface mirrors.
// p[0]: k, c of the view's depth, the target's size.
// p[1]: the view's centre and the size of a pixel at distance 1 along x and y.
// p[2]: the view's region in pixels of the target (x0, y0, x1, y1).
// p[3] to p[5]: the 3 rows of the world-to-camera rotation matrix.
// p[6]: the ray's reach in the world, the thickness of a surface at distance 0 and its growth with
//   the distance, the steps.
// p[7]: the spread of the colour per unit of the ray's length, the share of the view's size over
//   which the edges fade, the cell step in pixels of the target (0 or <= 1.5 defaults to 2),
//   ambient fallback probe active (> 0.5).
@group(0) @binding(2) var depth_full: texture_2d<f32>;
@group(0) @binding(3) var reflect_full: texture_2d<f32>;
@group(0) @binding(4) var picture: texture_2d<f32>;
@group(0) @binding(5) var normal_full: texture_2d<f32>;
@group(0) @binding(6) var env_probe: texture_2d<f32>;

fn reflect_fallback(r_cam: vec3f, grazing: f32, ssr_color: vec3f, ssr_conf: f32) -> vec4f {
    if (u.p[7].w <= 0.5 || ssr_conf >= 0.999) {
        return vec4f(ssr_color, ssr_conf);
    }
    // Transform reflected ray from camera space to world space via transpose of u.p[3..5].
    let r_world = u.p[3].xyz * r_cam.x + u.p[4].xyz * r_cam.y + u.p[5].xyz * r_cam.z;
    let sq = dot(r_world, r_world);
    if (!(sq > 1e-12)) {
        return vec4f(ssr_color, ssr_conf);
    }
    let dir = r_world * inverseSqrt(sq);
    let env_col = max(textureSampleLevel(env_probe, linear_clamp, env_uv_from_dir(dir), 0.0).rgb, vec3f(0.0)) *
                  (1.0 + grazing);
    let fb_weight = ENV_FALLBACK_WEIGHT * (1.0 - ssr_conf);
    let total_conf = ssr_conf + fb_weight;
    let color = (ssr_color * ssr_conf + env_col * fb_weight) / max(total_conf, 1e-4);
    return vec4f(color, total_conf);
}

fn depth_at(pixel: vec2f) -> f32 {
    return depth_at_tex(depth_full, pixel, u.p[0].x, u.p[0].y);
}

const NORMAL_CROSS = array<vec2i, 4>(vec2i(-1, 0), vec2i(1, 0), vec2i(0, -1), vec2i(0, 1));

// The surface's normal at a pixel from the normal output alone (in camera space, facing the
// camera), or zero when none was written.
fn stored_normal(pixel: vec2i, z: f32) -> vec3f {
    let wn = textureLoad(normal_full, pixel, 0);
    if (wn.w > 0.0) {
        let decoded = wn.xyz * 2.0 - 1.0;
        let raw = vec3f(dot(u.p[3].xyz, decoded), dot(u.p[4].xyz, decoded), dot(u.p[5].xyz, decoded));
        let sq = dot(raw, raw);
        if (sq > 1e-12) {
            let n = raw * inverseSqrt(sq);
            let c = camera_point(vec2f(pixel) + 0.5, z, u.p[1]);
            return select(n, -n, dot(n, c) > 0.0);
        }
    }
    return vec3f(0.0);
}

// The surface's normal at a pixel in camera space, facing the camera: from the normal output when
// written (transformed from world space by u.p[3..5]), else from the depth plane around it.
fn surface_normal(pixel: vec2i, z: f32) -> vec3f {
    let n = stored_normal(pixel, z);
    if (dot(n, n) > 0.0) {
        return n;
    }
    return depth_normal_from(depth_full, u.p[0].x, u.p[0].y, u.p[1], pixel, z);
}

@fragment
fn reflect_trace(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let size = vec2i(u.p[0].zw) - vec2i(1);
    let step = select(2, i32(u.p[7].z), u.p[7].z > 1.5);
    // The pixel among the corners of the step x step cell that mirrors most, its class and roughness.
    var best = vec2i(-1);
    var share = 0.0;
    var lit = false;
    var roughness = 0.0;
    for (var i = 0; i < 4; i = i + 1) {
        let p = min(q * step + vec2i(i & 1, i >> 1) * (step - 1), size);
        let s = textureLoad(reflect_full, p, 0);
        if (s.r > share) {
            share = s.r;
            best = p;
            lit = reflect_is_lit(s.g);
            roughness = reflect_roughness(s.g);
        }
    }
    if (share <= 0.0) {
        return vec4f(0.0, 0.0, 0.0, -1.0);
    }
    let z = view_distance(textureLoad(depth_full, best, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        return vec4f(0.0, 0.0, 0.0, -1.0);
    }
    var n0 = stored_normal(best, z);
    let has_normal = dot(n0, n0) > 0.0;
    if (!has_normal) {
        n0 = depth_normal_from(depth_full, u.p[0].x, u.p[0].y, u.p[1], best, z);
        if (dot(n0, n0) == 0.0) {
            return vec4f(0.0, 0.0, 0.0, -1.0);
        }
    }
    // Smooth the stored normal across the 4-neighbour cross of pixels on the same plane and
    // orientation, keeping crisp corners sharp while removing split-normal seams between faces.
    var n_sum = n0;
    if (has_normal) {
        for (var ni = 0; ni < 4; ni = ni + 1) {
            let np = clamp(best + NORMAL_CROSS[ni], vec2i(0), size);
            let nd = view_distance(textureLoad(depth_full, np, 0).r, u.p[0].x, u.p[0].y);
            if (nd <= 0.0 || abs(nd - z) >= 0.02 * z) {
                continue;
            }
            let nb_n = stored_normal(np, nd);
            if (dot(nb_n, n0) > 0.85) {
                n_sum = n_sum + nb_n;
            }
        }
    }
    let centre = u.p[1];
    let start_pixel = vec2f(best) + 0.5;
    let c0 = camera_point(start_pixel, z, centre);
    var n = normalize(n_sum);
    n = select(n, -n, dot(n, c0) > 0.0);
    let v = normalize(c0);
    var r = reflect(v, n);
    // Roughness-driven stochastic ray cone jitter (zero at roughness 0 for exact classic mirrors).
    if (roughness > 0.02) {
        let up_ref = select(vec3f(0.0, 1.0, 0.0), vec3f(1.0, 0.0, 0.0), abs(r.y) > 0.9);
        let rt = normalize(cross(up_ref, r));
        let rb = cross(r, rt);
        let angle = gradient_noise(vec2f(q)) * 6.2831853;
        let mag = sqrt(gradient_noise(vec2f(q) + vec2f(17.0, 31.0))) * roughness * roughness * 0.14;
        let r_jit = normalize(r + (rt * cos(angle) + rb * sin(angle)) * mag);
        if (dot(r_jit, n) > 0.05) {
            r = r_jit;
        }
    }
    // A surface mirrors more at a grazing angle (the term of Schlick's form of Fresnel's law, up to
    // twice the reflection, softened on rough surfaces): a floor seen far off shines more than the
    // same floor seen from above.
    let grazing = pow(1.0 - clamp(-dot(n, v), 0.0, 1.0), 5.0) * (1.0 - 0.65 * roughness);
    // Skip grazing or downward rays that would immediately graze the starting surface.
    if (dot(r, n) <= 0.02) {
        return reflect_fallback(r, grazing, vec3f(0.0), 0.0);
    }
    // Bias the ray origin off the surface along its normal, held strictly in front of the camera.
    let bias = min(0.002 * z + 0.02, 0.25 * z);
    let origin = c0 + n * bias;
    // The end of the ray's reach, held in front of the camera.
    var reach = u.p[6].x;
    let near = min(0.05 * z + 0.05, 0.5 * (-origin.z));
    if (r.z > 0.0 && origin.z + r.z * reach > -near) {
        reach = (-near - origin.z) / r.z;
    }
    if (reach <= 0.0) {
        return reflect_fallback(r, grazing, vec3f(0.0), 0.0);
    }
    let c1 = origin + r * reach;
    let s0 = screen_point(origin, centre);
    var s1 = screen_point(c1, centre);
    let w0 = 1.0 / (-origin.z);
    var w1 = 1.0 / (-c1.z);
    // The part of the ray within the view's region.
    let region = u.p[2];
    let d = s1 - s0;
    var t_end = 1.0;
    if (d.x > 0.0) { t_end = min(t_end, (region.z - 0.5 - s0.x) / d.x); }
    if (d.x < 0.0) { t_end = min(t_end, (region.x + 0.5 - s0.x) / d.x); }
    if (d.y > 0.0) { t_end = min(t_end, (region.w - 0.5 - s0.y) / d.y); }
    if (d.y < 0.0) { t_end = min(t_end, (region.y + 0.5 - s0.y) / d.y); }
    t_end = max(t_end, 0.0);
    let length_pixels = length(d) * t_end;
    if (length_pixels < 2.0) {
        return reflect_fallback(r, grazing, vec3f(0.0), 0.0);
    }
    let steps = u.p[6].w;
    // The first step leaves the surface's own pixel and its neighbour.
    let t_first = min(2.5 / length(d), t_end);
    var t_before = t_first;
    var t_hit = -1.0;
    // The steps start at a different fraction of a step at each pixel (a noise that stays the same
    // from picture to picture), so that the stairs of the steps become a fine grain the filter
    // takes out.
    let jitter = gradient_noise(vec2f(q));
    for (var k = 0.0; k < steps; k = k + 1.0) {
        let t = mix(t_first, t_end, (k + jitter) / steps);
        let s = mix(s0, s1, t);
        let zr = 1.0 / mix(w0, w1, t);
        let zs = depth_at(s);
        if (zs > 0.0 && zr > zs) {
            // Behind a surface: a hit when within its thickness and the ray's own step, else the ray
            // passes behind it and goes on.
            if (zr - zs < u.p[6].y + u.p[6].z * zs + (zr - 1.0 / mix(w0, w1, t_before))) {
                t_hit = t;
                break;
            }
        } else {
            t_before = t;
        }
    }
    if (t_hit < 0.0) {
        return reflect_fallback(r, grazing, vec3f(0.0), 0.0);
    }
    // The crossing between the last step in front and the first behind, by halving.
    var lo = t_before;
    var hi = t_hit;
    for (var k = 0; k < 5; k = k + 1) {
        let t = 0.5 * (lo + hi);
        let zr = 1.0 / mix(w0, w1, t);
        let zs = depth_at(mix(s0, s1, t));
        if (zs > 0.0 && zr > zs) {
            hi = t;
        } else {
            lo = t;
        }
    }
    let hit = mix(s0, s1, hi);
    let zr = 1.0 / mix(w0, w1, hi);
    let zs = depth_at(hit);
    if (zs <= 0.0 || zr - zs > u.p[6].y + u.p[6].z * zs) {
        return reflect_fallback(r, grazing, vec3f(0.0), 0.0);
    }
    // A surface seen from behind is not what a mirror shows. A character or an object mirrors the
    // places alone: its own parts and its neighbours' would only break its shine into patches.
    let hit_pixel = clamp(vec2i(floor(hit)), vec2i(0), size);
    if (lit && reflect_is_lit(textureLoad(reflect_full, hit_pixel, 0).g)) {
        return reflect_fallback(r, grazing, vec3f(0.0), 0.0);
    }
    let hit_n = surface_normal(hit_pixel, zs);
    if (dot(hit_n, r) > 0.05) {
        return reflect_fallback(r, grazing, vec3f(0.0), 0.0);
    }
    // How far the ray went in the world, and rejection of coplanar self-hits on the starting plane.
    let hit_pos = camera_point(hit, zs, centre);
    let delta = hit_pos - c0;
    let travelled = length(delta);
    if (dot(hit_n, n) > 0.9 && (travelled < 0.08 * z + 0.1 || dot(delta, n) < 0.015 * z + 0.03)) {
        return reflect_fallback(r, grazing, vec3f(0.0), 0.0);
    }
    // The confidence: the edges of the view, the end of the reach, a ray that turns to the camera.
    let margin = u.p[7].y * min(region.z - region.x, region.w - region.y);
    let edge = min(min(hit.x - region.x, region.z - hit.x), min(hit.y - region.y, region.w - hit.y));
    let edge_fade = clamp(edge / max(margin, 1.0), 0.0, 1.0);
    let reach_fade = 1.0 - smoothstep(0.6 * u.p[6].x, u.p[6].x, travelled);
    let facing_fade = 1.0 - smoothstep(0.2, 0.6, r.z);
    let confidence = edge_fade * edge_fade * (3.0 - 2.0 * edge_fade) * reach_fade * facing_fade;
    // The colour, spread over a disc that grows with the ray's length. A character's or an object's
    // facets each mirror another part of the place, so their shine is spread wider, into the soft
    // colour of the place around them rather than its patches.
    var radius = clamp(u.p[7].x * travelled / (zs * centre.w) + roughness * roughness * 10.0, 0.0, 14.0);
    if (lit) {
        radius = max(radius, 10.0);
    }
    let tex = vec2f(textureDimensions(picture));
    var color = max(textureSampleLevel(picture, linear_clamp, hit / tex, 0.0).rgb, vec3f(0.0));
    if (radius > 0.5) {
        let a = radius * 0.7071;
        color = color * 0.2;
        color = color + 0.2 * max(textureSampleLevel(picture, linear_clamp, (hit + vec2f(a, a * 0.5)) / tex, 0.0).rgb, vec3f(0.0));
        color = color + 0.2 * max(textureSampleLevel(picture, linear_clamp, (hit + vec2f(-a * 0.5, a)) / tex, 0.0).rgb, vec3f(0.0));
        color = color + 0.2 * max(textureSampleLevel(picture, linear_clamp, (hit + vec2f(-a, -a * 0.5)) / tex, 0.0).rgb, vec3f(0.0));
        color = color + 0.2 * max(textureSampleLevel(picture, linear_clamp, (hit + vec2f(a * 0.5, -a)) / tex, 0.0).rgb, vec3f(0.0));
    }
    return reflect_fallback(r, grazing, color * (1.0 + grazing), confidence);
}

// ---- program reflect_filter
// The half-size reflections filtered across their neighbours of a similar depth, class and
// roughness: a circular Gaussian weighted mean over the 5 x 5 disc around each texel, clamped to
// half_rect bounds so stale texels outside the view region are never sampled.
// p[0]: k, c of the view's depth, the cell step in pixels of the target (0 or <= 1.5 defaults to 2), unused.
// p[1]: half_rect bounds (min_qx, min_qy, max_qx_excl, max_qy_excl); 0 defaults to full texture.
@group(0) @binding(2) var raw: texture_2d<f32>;
@group(0) @binding(3) var filter_depth: texture_2d<f32>;
@group(0) @binding(4) var filter_reflect: texture_2d<f32>;

@fragment
fn reflect_filter(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let here = textureLoad(raw, q, 0);
    if (here.a < 0.0) {
        return here;
    }
    let size = vec2i(textureDimensions(raw)) - vec2i(1);
    let full = vec2i(textureDimensions(filter_depth)) - vec2i(1);
    var min_q = vec2i(0);
    var max_q = size;
    if (u.p[1].z > u.p[1].x && u.p[1].w > u.p[1].y) {
        min_q = clamp(vec2i(u.p[1].xy), vec2i(0), size);
        max_q = clamp(vec2i(u.p[1].zw) - vec2i(1), min_q, size);
    }
    let step = select(2, i32(u.p[0].z), u.p[0].z > 1.5);
    let best_q = reflect_best_pixel(filter_reflect, q, step, full);
    let z = view_distance(textureLoad(filter_depth, best_q, 0).r, u.p[0].x, u.p[0].y);
    let g_here = textureLoad(filter_reflect, best_q, 0).g;
    let lit = reflect_is_lit(g_here);
    let rough = reflect_roughness(g_here);
    let spacing = select(1, select(2, 3, rough > 0.65), lit || rough > 0.30);
    let sigma2 = mix(3.0, 8.0, rough * rough);
    let inv_sigma = 1.44269504 / (0.02 * z + 1e-4);
    var sum = vec4f(0.0);
    var weights = 0.0;
    for (var y = -2; y <= 2; y = y + 1) {
        for (var x = -2; x <= 2; x = x + 1) {
            let r2 = f32(x * x + y * y);
            if (r2 > 5.5) {
                continue;
            }
            let c = q + vec2i(x, y) * spacing;
            if (any(c < min_q) || any(c > max_q)) {
                continue;
            }
            let s = textureLoad(raw, c, 0);
            if (s.a < 0.0) {
                continue;
            }
            let best_c = reflect_best_pixel(filter_reflect, c, step, full);
            let g_nb = textureLoad(filter_reflect, best_c, 0).g;
            if (reflect_is_lit(g_nb) != lit) {
                continue;
            }
            let rough_w = exp2(-abs(reflect_roughness(g_nb) - rough) * 6.0);
            let d = view_distance(textureLoad(filter_depth, best_c, 0).r, u.p[0].x, u.p[0].y);
            let radial = exp2(-r2 * (1.44269504 / sigma2)) * (1.0 - smoothstep(3.5, 6.0, r2));
            let w = exp2(-abs(d - z) * inv_sigma) * radial * rough_w;
            sum = sum + vec4f(s.rgb * s.a, s.a) * w;
            weights = weights + w;
        }
    }
    if (weights <= 1e-5) {
        return here;
    }
    let confidence = sum.a / weights;
    let color = select(here.rgb, sum.rgb / sum.a, sum.a > 1e-4);
    return vec4f(color, confidence);
}

// ---- program reflect_filter_normal
// Normal-, class-, roughness-, and depth-aware version of reflect_filter: reads ZR_GPU_OUTPUT_NORMAL
// at binding 5 to reject reflection bleed across 90-degree wall-floor creases while keeping smooth
// curved surfaces blended.
// p[0]: k, c of the view's depth, the cell step in pixels of the target (0 or <= 1.5 defaults to 2), unused.
// p[1]: half_rect bounds (min_qx, min_qy, max_qx_excl, max_qy_excl); 0 defaults to full texture.
@group(0) @binding(2) var raw: texture_2d<f32>;
@group(0) @binding(3) var filter_depth: texture_2d<f32>;
@group(0) @binding(4) var filter_reflect: texture_2d<f32>;
@group(0) @binding(5) var filter_normal: texture_2d<f32>;

@fragment
fn reflect_filter_normal(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let here = textureLoad(raw, q, 0);
    if (here.a < 0.0) {
        return here;
    }
    let size = vec2i(textureDimensions(raw)) - vec2i(1);
    let full = vec2i(textureDimensions(filter_depth)) - vec2i(1);
    var min_q = vec2i(0);
    var max_q = size;
    if (u.p[1].z > u.p[1].x && u.p[1].w > u.p[1].y) {
        min_q = clamp(vec2i(u.p[1].xy), vec2i(0), size);
        max_q = clamp(vec2i(u.p[1].zw) - vec2i(1), min_q, size);
    }
    let step = select(2, i32(u.p[0].z), u.p[0].z > 1.5);
    let best_q = reflect_best_pixel(filter_reflect, q, step, full);
    let z = view_distance(textureLoad(filter_depth, best_q, 0).r, u.p[0].x, u.p[0].y);
    let g_here = textureLoad(filter_reflect, best_q, 0).g;
    let lit = reflect_is_lit(g_here);
    let rough = reflect_roughness(g_here);
    let n_here = decode_world_normal(textureLoad(filter_normal, best_q, 0));
    let spacing = select(1, select(2, 3, rough > 0.65), lit || rough > 0.30);
    let sigma2 = mix(3.0, 8.0, rough * rough);
    let inv_sigma = 1.44269504 / (0.02 * z + 1e-4);
    var sum = vec4f(0.0);
    var weights = 0.0;
    for (var y = -2; y <= 2; y = y + 1) {
        for (var x = -2; x <= 2; x = x + 1) {
            let r2 = f32(x * x + y * y);
            if (r2 > 5.5) {
                continue;
            }
            let c = q + vec2i(x, y) * spacing;
            if (any(c < min_q) || any(c > max_q)) {
                continue;
            }
            let s = textureLoad(raw, c, 0);
            if (s.a < 0.0) {
                continue;
            }
            let best_c = reflect_best_pixel(filter_reflect, c, step, full);
            let g_nb = textureLoad(filter_reflect, best_c, 0).g;
            if (reflect_is_lit(g_nb) != lit) {
                continue;
            }
            var norm_w = 1.0;
            if (n_here.w > 0.5) {
                let n_nb = decode_world_normal(textureLoad(filter_normal, best_c, 0));
                if (n_nb.w > 0.5) {
                    let ndot = max(dot(n_here.xyz, n_nb.xyz), 0.0);
                    if ((!lit && ndot < 0.25) || ndot < 0.1) {
                        continue;
                    }
                    norm_w = select(smoothstep(0.25, 0.85, ndot), ndot * ndot, lit);
                }
            }
            let rough_w = exp2(-abs(reflect_roughness(g_nb) - rough) * 6.0);
            let d = view_distance(textureLoad(filter_depth, best_c, 0).r, u.p[0].x, u.p[0].y);
            let radial = exp2(-r2 * (1.44269504 / sigma2)) * (1.0 - smoothstep(3.5, 6.0, r2));
            let w = exp2(-abs(d - z) * inv_sigma) * radial * rough_w * norm_w;
            sum = sum + vec4f(s.rgb * s.a, s.a) * w;
            weights = weights + w;
        }
    }
    if (weights <= 1e-5) {
        return here;
    }
    let confidence = sum.a / weights;
    let color = select(here.rgb, sum.rgb / sum.a, sum.a > 1e-4);
    return vec4f(color, confidence);
}

// ---- shared reflect_shadow
// Shared dynamic shadow-map bindings and 2 x 2 PCF attenuation used by all shadowed reflect_apply*
// programs (inserted by zr_reflect::program_source whenever the entry name contains "shadowed").
struct ShadowReceive {
    matrix: array<mat4x4f, 4>,
    texel: array<vec4f, 4>,
    direction: vec4f,
    view: vec4f,
    fade: vec4f,
    params: vec4f,
    floors: array<vec4f, 64>,
    window: array<vec4f, 4>,  // the whole cascade beside the part its layer holds (ZrGpuShadowReceive.window)
}
@group(1) @binding(1) var<uniform> shadow: ShadowReceive;
@group(1) @binding(2) var shadow_map: texture_depth_2d_array;
@group(1) @binding(3) var shadow_owner: texture_2d_array<u32>;
@group(1) @binding(4) var shadow_sampler: sampler;
@group(1) @binding(5) var shadow_tiles: texture_2d_array<f32>;
@group(1) @binding(6) var shadow_tile_owners: texture_2d_array<u32>;
@group(1) @binding(7) var shadow_compare: sampler_comparison;
@group(1) @binding(8) var shadow_receiver: texture_depth_2d_array;

const SHADOW_MIXED: u32 = 0xFFFFFFFFu;
const SHADOW_FLOORS: u32 = 256u;
const SHADOW_RECV_DIRS = array<vec2f, 12>(
    vec2f( 1.000000,  0.000000),
    vec2f( 0.866025,  0.500000),
    vec2f( 0.500000,  0.866025),
    vec2f( 0.000000,  1.000000),
    vec2f(-0.500000,  0.866025),
    vec2f(-0.866025,  0.500000),
    vec2f(-1.000000,  0.000000),
    vec2f(-0.866025, -0.500000),
    vec2f(-0.500000, -0.866025),
    vec2f( 0.000000, -1.000000),
    vec2f( 0.500000, -0.866025),
    vec2f( 0.866025, -0.500000),
);
const SHADOW_RECV_RADII = array<f32, 5>(0.15, 0.35, 0.57, 0.79, 1.0);
const SHADOW_RECV_COS30: f32 = 0.8660254;
const SHADOW_RECV_SIN30: f32 = 0.5;

fn shadow_recv_is_open(uv: vec2f, off: vec2f, feather_uv: f32, recv_depth: f32,
                       slope_uv: vec2f, size: f32, layer: u32) -> bool {
    let suv = uv + off * feather_uv;
    if (any(suv < vec2f(0.0)) || any(suv >= vec2f(1.0))) {
        return false;
    }
    let gather_pt = (floor(suv * size - vec2f(0.5)) + vec2f(1.0)) / size;
    let g = textureGather(shadow_receiver, shadow_sampler, gather_pt, layer);
    let d = recv_depth + dot(slope_uv, off);
    let open4 = (g < vec4f(0.99999)) & (g >= vec4f(d));
    return u32(open4.x) + u32(open4.y) + u32(open4.z) + u32(open4.w) >= 3u;
}

fn shadow_recv_refine(uv: vec2f, dir: vec2f, lo_in: f32, hi_in: f32, feather_uv: f32,
                      recv_depth: f32, slope_uv: vec2f, size: f32, layer: u32) -> f32 {
    var lo = lo_in;
    var hi = hi_in;
    for (var s = 0; s < 3; s = s + 1) {
        let mid = 0.5 * (lo + hi);
        if (shadow_recv_is_open(uv, dir * mid, feather_uv, recv_depth, slope_uv, size, layer)) {
            hi = mid;
        } else {
            lo = mid;
        }
    }
    return 0.5 * (lo + hi);
}

// shadow_receiver_keep of lighting.wgsl.
fn shadow_receiver_keep(uv: vec2f, depth: f32, recv_depth: f32, halo: f32, k: u32, size: f32,
                        inv_size: f32, texel: vec4f, inv_depth: f32, n: vec3f, facing: f32) -> f32 {
    let halo_occ =
        textureSampleCompareLevel(shadow_receiver, shadow_compare, uv, k, recv_depth) +
        textureSampleCompareLevel(shadow_receiver, shadow_compare, uv + vec2f(-halo, -halo), k, recv_depth) +
        textureSampleCompareLevel(shadow_receiver, shadow_compare, uv + vec2f( halo, -halo), k, recv_depth) +
        textureSampleCompareLevel(shadow_receiver, shadow_compare, uv + vec2f(-halo,  halo), k, recv_depth) +
        textureSampleCompareLevel(shadow_receiver, shadow_compare, uv + vec2f( halo,  halo), k, recv_depth);
    if (halo_occ <= 0.0) {
        return 1.0;
    }
    let gather_pt = (floor(uv * size - vec2f(0.5)) + vec2f(1.0)) * inv_size;
    let g = textureGather(shadow_receiver, shadow_sampler, gather_pt, k);
    let open_here = (g >= vec4f(recv_depth)) & (g < vec4f(0.99999));
    if (u32(open_here.x) + u32(open_here.y) + u32(open_here.z) + u32(open_here.w) >= 3u) {
        return 1.0;
    }
    var min_recv = min(min(g.x, g.y), min(g.z, g.w));
    if (min_recv >= recv_depth) {
        let g0 = textureGather(shadow_receiver, shadow_sampler, uv + vec2f(-halo, -halo), k);
        let g1 = textureGather(shadow_receiver, shadow_sampler, uv + vec2f( halo, -halo), k);
        let g2 = textureGather(shadow_receiver, shadow_sampler, uv + vec2f(-halo,  halo), k);
        let g3 = textureGather(shadow_receiver, shadow_sampler, uv + vec2f( halo,  halo), k);
        let m01 = min(min(g0, g1), min(g2, g3));
        min_recv = min(min_recv, min(min(m01.x, m01.y), min(m01.z, m01.w)));
    }
    let recv_sep = max(depth - min_recv, 0.0) / max(inv_depth, 1e-6);
    let feather_world = clamp(0.28 * recv_sep, 0.04 * shadow.fade.z, 0.16 * shadow.fade.z);
    let span = max(texel.x * size, 1e-6);
    let feather_uv = min(feather_world / span, 0.08);
    let ln = (shadow.matrix[k] * vec4f(n, 0.0)).xy * (0.5 * span);
    let slope_uv = vec2f(ln.x, -ln.y) * (feather_world * inv_depth / max(facing, 0.25));
    let layer = k;

    var hit_r = array<f32, 12>(2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0);
    var hit_lo = array<f32, 12>(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    var best_r = 2.0;
    var best_ri = 5u;
    var prev_r = 0.0;
    for (var ri = 0u; ri < 5u; ri = ri + 1u) {
        let r = SHADOW_RECV_RADII[ri];
        for (var i = 0u; i < 12u; i = i + 1u) {
            if (shadow_recv_is_open(uv, SHADOW_RECV_DIRS[i] * r, feather_uv, recv_depth, slope_uv, size, layer)) {
                hit_r[i] = r;
                hit_lo[i] = prev_r;
                best_r = r;
                best_ri = ri;
            }
        }
        if (best_r < 1.5) {
            break;
        }
        prev_r = r;
    }
    if (best_r > 1.5) {
        return 0.0;
    }
    var best_d = 2.0;
    var best_i = 0u;
    var ref_d = array<f32, 12>(2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0, 2.0);
    for (var i = 0u; i < 12u; i = i + 1u) {
        if (hit_r[i] == best_r) {
            let d = shadow_recv_refine(uv, SHADOW_RECV_DIRS[i], hit_lo[i], hit_r[i],
                                       feather_uv, recv_depth, slope_uv, size, layer);
            ref_d[i] = d;
            if (d < best_d) {
                best_d = d;
                best_i = i;
            }
        }
    }
    let d0 = best_d;
    let im = (best_i + 11u) % 12u;
    if (hit_r[im] > 1.5) {
        var n_prev = best_r;
        for (var ri = best_ri + 1u; ri < 5u; ri = ri + 1u) {
            let r = SHADOW_RECV_RADII[ri];
            if (shadow_recv_is_open(uv, SHADOW_RECV_DIRS[im] * r, feather_uv, recv_depth, slope_uv, size, layer)) {
                hit_r[im] = r;
                hit_lo[im] = n_prev;
                break;
            }
            n_prev = r;
        }
    }
    if (hit_r[im] < 1.5) {
        var dn = ref_d[im];
        if (dn > 1.5) {
            dn = shadow_recv_refine(uv, SHADOW_RECV_DIRS[im], hit_lo[im], hit_r[im],
                                    feather_uv, recv_depth, slope_uv, size, layer);
        }
        best_d = min(best_d, dn);
        if (d0 * SHADOW_RECV_COS30 < dn && dn * SHADOW_RECV_COS30 < d0) {
            let d_perp = (d0 * dn * SHADOW_RECV_SIN30) /
                         length(vec2f(d0 - dn * SHADOW_RECV_COS30, dn * SHADOW_RECV_SIN30));
            best_d = min(best_d, d_perp);
        }
    }
    let ip = (best_i + 1u) % 12u;
    if (hit_r[ip] > 1.5) {
        var n_prev = best_r;
        for (var ri = best_ri + 1u; ri < 5u; ri = ri + 1u) {
            let r = SHADOW_RECV_RADII[ri];
            if (shadow_recv_is_open(uv, SHADOW_RECV_DIRS[ip] * r, feather_uv, recv_depth, slope_uv, size, layer)) {
                hit_r[ip] = r;
                hit_lo[ip] = n_prev;
                break;
            }
            n_prev = r;
        }
    }
    if (hit_r[ip] < 1.5) {
        var dn = ref_d[ip];
        if (dn > 1.5) {
            dn = shadow_recv_refine(uv, SHADOW_RECV_DIRS[ip], hit_lo[ip], hit_r[ip],
                                    feather_uv, recv_depth, slope_uv, size, layer);
        }
        best_d = min(best_d, dn);
        if (d0 * SHADOW_RECV_COS30 < dn && dn * SHADOW_RECV_COS30 < d0) {
            let d_perp = (d0 * dn * SHADOW_RECV_SIN30) /
                         length(vec2f(d0 - dn * SHADOW_RECV_COS30, dn * SHADOW_RECV_SIN30));
            best_d = min(best_d, d_perp);
        }
    }
    let keep = 1.0 - smoothstep(0.0, 1.0, clamp(best_d, 0.0, 1.0));
    return keep * keep;
}

fn shadow_floor_keep_ground(ground: f32, height: f32) -> f32 {
    let below = (ground - height) * shadow.params.w;
    return 1.0 - smoothstep(shadow.fade.z, shadow.fade.z + shadow.fade.w, below);
}

fn shadow_floor_keep(owner: u32, height: f32) -> f32 {
    if (owner == 0u || owner > SHADOW_FLOORS) {
        return 1.0;
    }
    let ground = shadow.floors[(owner - 1u) / 4u][(owner - 1u) % 4u];
    return shadow_floor_keep_ground(ground, height);
}

fn shadow_tiles_read(uv: vec2f, size: f32, spacing: f32, layer: u32, depth: f32, owner: u32, height: f32) -> vec4<bool> {
    let tiles_w = max(textureDimensions(shadow_tiles).x, 1u);
    let shift = firstTrailingBit(u32(size)) - firstTrailingBit(tiles_w);
    let tile = 1u << shift;
    let centre = uv * size - vec2f(0.5);
    let last = vec2f(size - 1.0);
    let middle = vec2u(clamp(floor(centre), vec2f(0.0), last)) >> vec2u(shift);
    let reach_s = 0.5 * spacing;
    if (reach_s + 2.0 > f32(tile)) {
        let reach = vec2f(reach_s);
        let lo = vec2u(clamp(floor(centre - reach) - vec2f(1.0), vec2f(0.0), last)) >> vec2u(shift);
        let hi = vec2u(clamp(floor(centre + reach) + vec2f(2.0), vec2f(0.0), last)) >> vec2u(shift);
        if (any(lo + vec2u(1u) < middle) || any(hi > middle + vec2u(1u))) {
            return vec4<bool>(false, true, false, true);
        }
    }
    let depths = textureLoad(shadow_tiles, middle, layer, 0);
    if (depth <= depths.x) {
        return vec4<bool>(true, false, false, false);
    }
    let casters = textureLoad(shadow_tile_owners, middle, layer, 0).r;
    let own = owner != 0u && (casters == owner || casters == SHADOW_MIXED);
    var lit = owner != 0u && (casters == owner || casters == 0u);
    var whole = depth > depths.y && !own;
    var read = own;
    var need_floor = false;
    if (casters == SHADOW_MIXED) {
        if (depths.w > -1e20) {
            let keep_worst = shadow_floor_keep_ground(depths.w, height);
            let keep_best = select(1.0, shadow_floor_keep_ground(depths.z, height),
                                   depths.z > -1e20 && depths.z < 1e20);
            if (keep_best <= 0.0) {
                lit = true;
            } else if (keep_worst < 1.0) {
                whole = false;
                read = true;
                need_floor = true;
            }
        }
    } else if (casters != 0u) {
        let keep = shadow_floor_keep(casters, height);
        if (keep <= 0.0) {
            lit = true;
        } else if (keep < 1.0) {
            whole = false;
            read = true;
            need_floor = true;
        }
    }
    return vec4<bool>(lit, read, whole, need_floor);
}

fn shadow_cover(p: vec3f, n: vec3f, owner: u32) -> f32 {
    let depth_in_view = dot(shadow.view.xyz, p) + shadow.view.w;
    let away = clamp((shadow.fade.y - depth_in_view) / max(shadow.fade.y - shadow.fade.x, 1e-6), 0.0, 1.0);
    if (away <= 0.0) {
        return 0.0;
    }
    let ndotl = dot(n, shadow.direction.xyz);
    let lit_side = smoothstep(0.0, 0.15, ndotl);
    if (lit_side <= 0.0) {
        return 0.0;
    }
    let weight_scale = away * lit_side;
    let count = min(u32(shadow.params.y), 4u);
    let size = shadow.params.z;
    let facing = clamp(ndotl, 0.0, 1.0);
    let turned = sqrt(max(1.0 - facing * facing, 0.0));
    for (var k = 0u; k < count; k = k + 1u) {
        let texel = shadow.texel[k];
        let q = shadow.matrix[k] * vec4f(p + n * (texel.x * texel.y * (0.25 + turned)), 1.0);
        let uv = vec2f(q.x * 0.5 + 0.5, 0.5 - q.y * 0.5);
        let margin = (0.5 * texel.w + 2.0) / size;
        let outside = any(uv < vec2f(margin)) || any(uv > vec2f(1.0 - margin));
        let window = shadow.window[k];
        if (outside || q.z > 1.0 || window.z < 0.0) {
            // In the cascade beside the part that its layer holds, or in one without a caster, whose layer is not drawn:
            // the point is lit.
            let beside = outside && window.z > 0.0 && all(abs(uv - window.xy) < vec2f(window.z - margin));
            if (q.z <= 1.0 && (beside || (!outside && window.z < 0.0))) {
                return 0.0;
            }
            continue;
        }
        let depth = q.z - texel.z;
        let tiles = shadow_tiles_read(uv, size, texel.w, k, depth, owner, p.y);
        if (tiles.x) {
            return 0.0;
        }
        let inv_size = 1.0 / size;
        var recv_keep = 1.0;
        if ((u32(shadow.direction.w) & (1u << k)) != 0u) {
            let inv_depth = texel.z / max(texel.x, 1e-6);
            let recv_margin = max(0.08 * shadow.fade.z, 2.0 * texel.x * (1.0 + turned / max(facing, 0.2))) * inv_depth;
            let recv_depth = depth - recv_margin;
            let halo = 0.5 * texel.w * inv_size;
            recv_keep = shadow_receiver_keep(uv, depth, recv_depth, halo, k, size, inv_size, texel,
                                             inv_depth, n, facing);
            if (recv_keep <= 0.0) {
                return 0.0;
            }
        }
        let eff_weight = weight_scale * recv_keep;
        if (tiles.z) {
            return eff_weight;
        }
        var cover = 0.0;
        if (!tiles.y) {
            let step = texel.w * inv_size;
            for (var j = 0; j < 2; j = j + 1) {
                let oy = (f32(j) - 0.5) * step;
                for (var i = 0; i < 2; i = i + 1) {
                    let sample_uv = uv + vec2f((f32(i) - 0.5) * step, oy);
                    cover = cover + textureSampleCompareLevel(shadow_map, shadow_compare, sample_uv, k, depth);
                }
            }
            return (cover * 0.25) * eff_weight;
        }
        let base_at = uv * size - vec2f(0.5);
        for (var j = 0; j < 2; j = j + 1) {
            let oy = (f32(j) - 0.5) * texel.w;
            for (var i = 0; i < 2; i = i + 1) {
                let at = base_at + vec2f((f32(i) - 0.5) * texel.w, oy);
                let corner = floor(at);
                let point = (corner + vec2f(1.0)) * inv_size;
                let stored = textureGather(shadow_map, shadow_sampler, point, k);
                let cmp = vec4f(depth) > stored;
                if (!any(cmp)) {
                    continue;
                }
                let f = at - corner;
                let bilinear = vec4f((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));
                let words = textureGather(0, shadow_owner, shadow_sampler, point, k);
                if (!tiles.w) {
                    let mask = select(vec4f(0.0), vec4f(1.0), cmp & (vec4<bool>(owner == 0u) | (words != vec4u(owner))));
                    cover = cover + dot(bilinear, mask);
                } else {
                    for (var c = 0; c < 4; c = c + 1) {
                        if (cmp[c] && (owner == 0u || words[c] != owner)) {
                            cover = cover + bilinear[c] * shadow_floor_keep(words[c], p.y);
                        }
                    }
                }
            }
        }
        return (cover * 0.25) * eff_weight;
    }
    return 0.0;
}

fn eval_shadow_keep(depth_tex: texture_2d<f32>, normal_tex: texture_2d<f32>, p: vec2i, z: f32,
                    refl_g: f32) -> f32 {
    if (u.p[1].z <= 0.5 || reflect_is_lit(refl_g)) {
        return 1.0;
    }
    let v = camera_point(vec2f(p) + 0.5, z, u.p[2]);
    let c4 = vec4f(v, 1.0);
    let world = vec3f(dot(u.p[3], c4), dot(u.p[4], c4), dot(u.p[5], c4));
    let raw_wn = decode_world_normal(textureLoad(normal_tex, p, 0));
    var wn = raw_wn.xyz;
    if (raw_wn.w <= 0.5) {
        let nv = depth_normal_from(depth_tex, u.p[0].x, u.p[0].y, u.p[2], p, z);
        if (dot(nv, nv) > 0.0) {
            let wv = vec3f(dot(u.p[3].xyz, nv), dot(u.p[4].xyz, nv), dot(u.p[5].xyz, nv));
            let sq = dot(wv, wv);
            if (sq > 1e-12) {
                wn = wv * inverseSqrt(sq);
            }
        }
    }
    if (dot(wn, wn) > 0.0) {
        let cover = shadow_cover(world, wn, 0u);
        return clamp(1.0 - cover * u.p[1].w, 0.0, 1.0);
    }
    return 1.0;
}

// ---- program reflect_apply
// The reflections brought to the target's size and composited over before via safe_screen (without
// dynamic shadows, single-tap AO). Used for RGBA16F safe-screen (Classic and HDR) and debug views.
// p[0]: k, c of the view's depth, the strength, the trace cell step (0 or <= 1.5 defaults to 2).
// p[1]: the debug view (0 normal, 1 share, 2 confidence, 3 reflection, 4 raw reflection), dither, unused, unused.
// p[2]: the view's centre and pixel size at distance 1 along x and y.
// p[6]: half_rect bounds (min_qx, min_qy, max_qx_excl, max_qy_excl); 0 defaults to full texture.
// p[7]: hdr (1 on), unused, unused, unused.
@group(0) @binding(2) var traced: texture_2d<f32>;
@group(0) @binding(3) var target_depth: texture_2d<f32>;
@group(0) @binding(4) var target_reflect: texture_2d<f32>;
@group(0) @binding(5) var before: texture_2d<f32>;
@group(0) @binding(6) var target_occ: texture_2d<f32>;

@fragment
fn reflect_apply(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    let color = textureLoad(before, p, 0);
    let refl = textureLoad(target_reflect, p, 0);
    let share = refl.r;
    let view = u.p[1].x;
    if (share <= 0.0) {
        if (view > 0.5) {
            return vec4f(color.rgb * 0.35, color.a);
        }
        return color;
    }
    let z = view_distance(textureLoad(target_depth, p, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        return color;
    }
    let upsampled = reflect_upsample(traced, target_depth, target_reflect, in.position.xy, z,
                                     u.p[0].x, u.p[0].y, select(2.0, u.p[0].w, u.p[0].w > 1.5), u.p[6]);
    let occ_uv = in.position.xy / vec2f(textureDimensions(target_depth));
    let ao_rgb = textureSampleLevel(target_occ, linear_clamp, occ_uv, 0.0).rgb;
    let spec_occ = eval_spec_occ(ao_rgb, target_depth, u.p[0].x, u.p[0].y, u.p[2], p, z, refl.g);
    return reflect_composite(color, upsampled.rgb, share, u.p[0].z, upsampled.a, spec_occ, view, u.p[1].y,
                             u.p[7].x, in.position.xy);
}

// ---- program reflect_apply_ao
// Depth-aware 2 x 2 bilateral AO version of reflect_apply.
// p[7]: hdr (1 on), unused, occlusion_d, unused.
@group(0) @binding(2) var traced: texture_2d<f32>;
@group(0) @binding(3) var target_depth: texture_2d<f32>;
@group(0) @binding(4) var target_reflect: texture_2d<f32>;
@group(0) @binding(5) var before: texture_2d<f32>;
@group(0) @binding(6) var target_occ: texture_2d<f32>;
@group(0) @binding(7) var target_occ_dist: texture_2d<f32>;

@fragment
fn reflect_apply_ao(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    let color = textureLoad(before, p, 0);
    let refl = textureLoad(target_reflect, p, 0);
    let share = refl.r;
    let view = u.p[1].x;
    if (share <= 0.0) {
        if (view > 0.5) {
            return vec4f(color.rgb * 0.35, color.a);
        }
        return color;
    }
    let z = view_distance(textureLoad(target_depth, p, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        return color;
    }
    let upsampled = reflect_upsample(traced, target_depth, target_reflect, in.position.xy, z,
                                     u.p[0].x, u.p[0].y, select(2.0, u.p[0].w, u.p[0].w > 1.5), u.p[6]);
    let ao_rgb = sample_occ_bilateral(target_occ, target_occ_dist, target_depth, in.position.xy, z, u.p[7].z);
    let spec_occ = eval_spec_occ(ao_rgb, target_depth, u.p[0].x, u.p[0].y, u.p[2], p, z, refl.g);
    return reflect_composite(color, upsampled.rgb, share, u.p[0].z, upsampled.a, spec_occ, view, u.p[1].y,
                             u.p[7].x, in.position.xy);
}

// ---- program reflect_apply_shadowed
// Shadow-aware version of reflect_apply (single-tap AO).
@group(0) @binding(2) var traced: texture_2d<f32>;
@group(0) @binding(3) var target_depth: texture_2d<f32>;
@group(0) @binding(4) var target_reflect: texture_2d<f32>;
@group(0) @binding(5) var before: texture_2d<f32>;
@group(0) @binding(6) var target_normal: texture_2d<f32>;
@group(0) @binding(7) var target_occ: texture_2d<f32>;

@fragment
fn reflect_apply_shadowed(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    let color = textureLoad(before, p, 0);
    let refl = textureLoad(target_reflect, p, 0);
    let share = refl.r;
    let view = u.p[1].x;
    if (share <= 0.0) {
        if (view > 0.5) {
            return vec4f(color.rgb * 0.35, color.a);
        }
        return color;
    }
    let z = view_distance(textureLoad(target_depth, p, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        return color;
    }
    let upsampled = reflect_upsample(traced, target_depth, target_reflect, in.position.xy, z,
                                     u.p[0].x, u.p[0].y, select(2.0, u.p[0].w, u.p[0].w > 1.5), u.p[6]);
    var shadow_keep = 1.0;
    if (upsampled.a > 0.0 && view <= 0.5) {
        shadow_keep = eval_shadow_keep(target_depth, target_normal, p, z, refl.g);
    }
    let occ_uv = in.position.xy / vec2f(textureDimensions(target_depth));
    let ao_rgb = textureSampleLevel(target_occ, linear_clamp, occ_uv, 0.0).rgb;
    let spec_occ = eval_spec_occ(ao_rgb, target_depth, u.p[0].x, u.p[0].y, u.p[2], p, z, refl.g);
    return reflect_composite(color, upsampled.rgb, share, u.p[0].z, upsampled.a, shadow_keep * spec_occ, view,
                             u.p[1].y, u.p[7].x, in.position.xy);
}

// ---- program reflect_apply_shadowed_ao
// Shadow-aware + depth-aware 2 x 2 bilateral AO version of reflect_apply.
@group(0) @binding(2) var traced: texture_2d<f32>;
@group(0) @binding(3) var target_depth: texture_2d<f32>;
@group(0) @binding(4) var target_reflect: texture_2d<f32>;
@group(0) @binding(5) var before: texture_2d<f32>;
@group(0) @binding(6) var target_normal: texture_2d<f32>;
@group(0) @binding(7) var target_occ: texture_2d<f32>;
@group(0) @binding(8) var target_occ_dist: texture_2d<f32>;

@fragment
fn reflect_apply_shadowed_ao(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    let color = textureLoad(before, p, 0);
    let refl = textureLoad(target_reflect, p, 0);
    let share = refl.r;
    let view = u.p[1].x;
    if (share <= 0.0) {
        if (view > 0.5) {
            return vec4f(color.rgb * 0.35, color.a);
        }
        return color;
    }
    let z = view_distance(textureLoad(target_depth, p, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        return color;
    }
    let upsampled = reflect_upsample(traced, target_depth, target_reflect, in.position.xy, z,
                                     u.p[0].x, u.p[0].y, select(2.0, u.p[0].w, u.p[0].w > 1.5), u.p[6]);
    var shadow_keep = 1.0;
    if (upsampled.a > 0.0 && view <= 0.5) {
        shadow_keep = eval_shadow_keep(target_depth, target_normal, p, z, refl.g);
    }
    let ao_rgb = sample_occ_bilateral(target_occ, target_occ_dist, target_depth, in.position.xy, z, u.p[7].z);
    let spec_occ = eval_spec_occ(ao_rgb, target_depth, u.p[0].x, u.p[0].y, u.p[2], p, z, refl.g);
    return reflect_composite(color, upsampled.rgb, share, u.p[0].z, upsampled.a, shadow_keep * spec_occ, view,
                             u.p[1].y, u.p[7].x, in.position.xy);
}

// ---- program reflect_apply_screen
// Zero-copy hardware ZR_GPU_IMAGE_SCREEN path for RGBA8 targets (single-tap AO).
@group(0) @binding(2) var traced: texture_2d<f32>;
@group(0) @binding(3) var target_depth: texture_2d<f32>;
@group(0) @binding(4) var target_reflect: texture_2d<f32>;
@group(0) @binding(5) var target_occ: texture_2d<f32>;

@fragment
fn reflect_apply_screen(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    let refl = textureLoad(target_reflect, p, 0);
    let share = refl.r;
    if (share <= 0.0) {
        discard;
    }
    let z = view_distance(textureLoad(target_depth, p, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        discard;
    }
    let upsampled = reflect_upsample(traced, target_depth, target_reflect, in.position.xy, z,
                                     u.p[0].x, u.p[0].y, select(2.0, u.p[0].w, u.p[0].w > 1.5), u.p[6]);
    if (upsampled.a <= 0.0) {
        discard;
    }
    let occ_uv = in.position.xy / vec2f(textureDimensions(target_depth));
    let ao_rgb = textureSampleLevel(target_occ, linear_clamp, occ_uv, 0.0).rgb;
    let spec_occ = eval_spec_occ(ao_rgb, target_depth, u.p[0].x, u.p[0].y, u.p[2], p, z, refl.g);
    if (spec_occ <= 0.0) {
        discard;
    }
    return reflect_screen(upsampled.rgb, share, u.p[0].z, upsampled.a, spec_occ, u.p[1].y, u.p[7].x, in.position.xy);
}

// ---- program reflect_apply_screen_ao
// Zero-copy hardware ZR_GPU_IMAGE_SCREEN path for RGBA8 targets with depth-aware 2 x 2 bilateral AO.
@group(0) @binding(2) var traced: texture_2d<f32>;
@group(0) @binding(3) var target_depth: texture_2d<f32>;
@group(0) @binding(4) var target_reflect: texture_2d<f32>;
@group(0) @binding(5) var target_occ: texture_2d<f32>;
@group(0) @binding(6) var target_occ_dist: texture_2d<f32>;

@fragment
fn reflect_apply_screen_ao(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    let refl = textureLoad(target_reflect, p, 0);
    let share = refl.r;
    if (share <= 0.0) {
        discard;
    }
    let z = view_distance(textureLoad(target_depth, p, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        discard;
    }
    let upsampled = reflect_upsample(traced, target_depth, target_reflect, in.position.xy, z,
                                     u.p[0].x, u.p[0].y, select(2.0, u.p[0].w, u.p[0].w > 1.5), u.p[6]);
    if (upsampled.a <= 0.0) {
        discard;
    }
    let ao_rgb = sample_occ_bilateral(target_occ, target_occ_dist, target_depth, in.position.xy, z, u.p[7].z);
    let spec_occ = eval_spec_occ(ao_rgb, target_depth, u.p[0].x, u.p[0].y, u.p[2], p, z, refl.g);
    if (spec_occ <= 0.0) {
        discard;
    }
    return reflect_screen(upsampled.rgb, share, u.p[0].z, upsampled.a, spec_occ, u.p[1].y, u.p[7].x, in.position.xy);
}

// ---- program reflect_apply_shadowed_screen
// Zero-copy hardware ZR_GPU_IMAGE_SCREEN path for RGBA8 targets with dynamic shadows (single-tap AO).
@group(0) @binding(2) var traced: texture_2d<f32>;
@group(0) @binding(3) var target_depth: texture_2d<f32>;
@group(0) @binding(4) var target_reflect: texture_2d<f32>;
@group(0) @binding(5) var target_normal: texture_2d<f32>;
@group(0) @binding(6) var target_occ: texture_2d<f32>;

@fragment
fn reflect_apply_shadowed_screen(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    let refl = textureLoad(target_reflect, p, 0);
    let share = refl.r;
    if (share <= 0.0) {
        discard;
    }
    let z = view_distance(textureLoad(target_depth, p, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        discard;
    }
    let upsampled = reflect_upsample(traced, target_depth, target_reflect, in.position.xy, z,
                                     u.p[0].x, u.p[0].y, select(2.0, u.p[0].w, u.p[0].w > 1.5), u.p[6]);
    if (upsampled.a <= 0.0) {
        discard;
    }
    let shadow_keep = eval_shadow_keep(target_depth, target_normal, p, z, refl.g);
    let occ_uv = in.position.xy / vec2f(textureDimensions(target_depth));
    let ao_rgb = textureSampleLevel(target_occ, linear_clamp, occ_uv, 0.0).rgb;
    let spec_occ = eval_spec_occ(ao_rgb, target_depth, u.p[0].x, u.p[0].y, u.p[2], p, z, refl.g);
    let keep = shadow_keep * spec_occ;
    if (keep <= 0.0) {
        discard;
    }
    return reflect_screen(upsampled.rgb, share, u.p[0].z, upsampled.a, keep, u.p[1].y, u.p[7].x, in.position.xy);
}

// ---- program reflect_apply_shadowed_screen_ao
// Zero-copy hardware ZR_GPU_IMAGE_SCREEN path for RGBA8 targets with dynamic shadows and 2 x 2 bilateral AO.
@group(0) @binding(2) var traced: texture_2d<f32>;
@group(0) @binding(3) var target_depth: texture_2d<f32>;
@group(0) @binding(4) var target_reflect: texture_2d<f32>;
@group(0) @binding(5) var target_normal: texture_2d<f32>;
@group(0) @binding(6) var target_occ: texture_2d<f32>;
@group(0) @binding(7) var target_occ_dist: texture_2d<f32>;

@fragment
fn reflect_apply_shadowed_screen_ao(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    let refl = textureLoad(target_reflect, p, 0);
    let share = refl.r;
    if (share <= 0.0) {
        discard;
    }
    let z = view_distance(textureLoad(target_depth, p, 0).r, u.p[0].x, u.p[0].y);
    if (z <= 0.0) {
        discard;
    }
    let upsampled = reflect_upsample(traced, target_depth, target_reflect, in.position.xy, z,
                                     u.p[0].x, u.p[0].y, select(2.0, u.p[0].w, u.p[0].w > 1.5), u.p[6]);
    if (upsampled.a <= 0.0) {
        discard;
    }
    let shadow_keep = eval_shadow_keep(target_depth, target_normal, p, z, refl.g);
    let ao_rgb = sample_occ_bilateral(target_occ, target_occ_dist, target_depth, in.position.xy, z, u.p[7].z);
    let spec_occ = eval_spec_occ(ao_rgb, target_depth, u.p[0].x, u.p[0].y, u.p[2], p, z, refl.g);
    let keep = shadow_keep * spec_occ;
    if (keep <= 0.0) {
        discard;
    }
    return reflect_screen(upsampled.rgb, share, u.p[0].z, upsampled.a, keep, u.p[1].y, u.p[7].x, in.position.xy);
}
