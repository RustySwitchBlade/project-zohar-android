// Per-pixel lighting (ZrGpuLighting of zr_gpu.h), placed after draw.wgsl. The color programs of the
// scene's vertex stage (vertex_program of zr_scene.cpp) for one pixel: the normal is the vertices'
// normals interpolated and brought to length 1, the position the world position interpolated, c
// the vertex colors interpolated in screen space as the lit colors are. Every term is computed in
// plain floats and in the order of the vertex program, and nothing is cut to a whole number: the
// lanes are clamped to 0 to 255 once, at the end, where the vertex stage clamps and cuts each
// vertex's color.

struct Lighting {
    direction: array<vec4f, 3>,
    color: array<vec4f, 3>,
    ambient: vec4f,
    point_position: array<vec4f, 3>,
    point_color: array<vec4f, 3>,
    material: vec4f,       // M, and in w the scale of the point lights' distances
    specular: vec4f,       // S
    specular_color: vec4f, // the specular color alone
    camera: vec4f,
    modes: vec4u,          // program, flags, point count, squarings
    shadow: vec4u,         // the receiver's owner (ZrGpuShadowItem.owner), the key light
    direction_more: array<vec4f, 3>, // LIGHT_SIX_SPLIT: the lights 3 to 5
    color_more: array<vec4f, 3>,
    ambient_lower: vec4f,
    split_axis: vec4f,
}

// The shadow map of the key light (ZrGpuShadowReceive of zr_gpu.h).
struct ShadowReceive {
    matrix: array<mat4x4f, 4>,
    texel: array<vec4f, 4>, // a texel's size in the world, the normal offset in texels, the depth bias, the filter's spacing in texels
    direction: vec4f,       // toward the light
    view: vec4f,            // a point's depth in the view is dot(view.xyz, p) + view.w
    fade: vec4f,            // the depths where the shadows start to fade out and where they end
    params: vec4f, // darkness, cascades, texels along a side, 1 when y grows upward and -1 when downward
    floors: array<vec4f, 64>, // the ground of each casting object (ZrGpuShadowReceive.floors)
    window: array<vec4f, 4>,  // the whole cascade beside the part its layer holds (ZrGpuShadowReceive.window)
    reach: array<vec4f, 2>,   // the rectangle across the light that holds every shadow (ZrGpuShadowReceive.reach)
    cells: array<vec4u, 32>,  // its cells on which one may fall, 64 x 64 bits (ZrGpuShadowReceive.cells)
}

@group(2) @binding(0) var<storage, read> lighting: array<Lighting>;
@group(2) @binding(1) var<uniform> shadow: ShadowReceive;
@group(2) @binding(2) var shadow_map: texture_depth_2d_array;
@group(2) @binding(3) var shadow_owner: texture_2d_array<u32>;
@group(2) @binding(4) var shadow_sampler: sampler;
// What lies around each tile of the map's layers (shadow_tiles.wgsl): the nearest depth, and the
// owner of the casters.
@group(2) @binding(5) var shadow_tiles: texture_2d_array<f32>;
@group(2) @binding(6) var shadow_tile_owners: texture_2d_array<u32>;
@group(2) @binding(7) var shadow_compare: sampler_comparison;
@group(2) @binding(8) var shadow_receiver: texture_depth_2d_array;

// The owner of casters of several objects, as shadow_tiles.wgsl makes it.
const SHADOW_MIXED: u32 = 0xFFFFFFFFu;
// The objects whose ground the parameters hold (ZR_GPU_SHADOW_FLOORS of zr_gpu.h).
const SHADOW_FLOORS: u32 = 256u;

const LIGHT_PROGRAM_LIGHT: u32 = 0u;
const LIGHT_PROGRAM_HIGHLIGHT: u32 = 1u;
const LIGHT_PROGRAM_TWO_STRIPS: u32 = 2u;
const LIGHT_PROGRAM_REFLECTION: u32 = 3u;
const LIGHT_PROGRAM_HIGHLIGHT_STRIP: u32 = 4u;
const LIGHT_PROGRAM_SHADE: u32 = 5u;
const LIGHT_POINTS: u32 = 1u;
const LIGHT_ADD_RIGID: u32 = 2u;
const LIGHT_ADD_SKINNED: u32 = 4u;
const LIGHT_FRONT: u32 = 8u;
const LIGHT_SHADOW: u32 = 16u;
const LIGHT_SHADOW_SHARE: u32 = 32u;
const LIGHT_SIX_SPLIT: u32 = 64u;
const LIGHT_FIELD: u32 = 128u;
// The weights of the filter's rows and columns of samples, at -1.5, -0.5, 0.5 and 1.5 spacings from
// the point: a Gaussian of a deviation of one spacing.
const SHADOW_WEIGHTS = array<f32, 4>(0.368, 1.0, 1.0, 0.368);
const SHADOW_WEIGHT_TOTAL: f32 = 7.485696; // (0.368 + 1.0 + 1.0 + 0.368)^2
// PCSS variable-penumbra constants: compact 8-tap Vogel disk (tap 0 at center so thin casters are
// never missed) clamped within the conservative shadow_tiles halo (1.5 * max_spacing + 2 <= tile).
const SHADOW_PCSS_MIN_PENUMBRA: f32 = 0.35;
const SHADOW_PCSS_MAX_PENUMBRA: f32 = 1.5;
const SHADOW_PCSS_LIGHT_SIZE: f32 = 0.05;
const SHADOW_VOGEL = array<vec2f, 8>(
    vec2f( 0.000000,  0.000000),
    vec2f(-0.319290,  0.292502),
    vec2f( 0.048870, -0.556878),
    vec2f( 0.402454,  0.524921),
    vec2f(-0.738534, -0.130650),
    vec2f( 0.699596, -0.445044),
    vec2f(-0.234538,  0.870343),
    vec2f(-0.446537, -0.859142),
);
// 12 unit directions (every 30 deg) for signed-distance feathering of static-receiver occlusion
// (shadow_receiver_keep): only runs on shadowed pixels whose PCF footprint touches a static
// occluder (e.g. a sofa or bench), keeping open-floor shadows on the fast path.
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
    // Require a solid 2x2 neighborhood (>= 3/4 texels) of real open floor so 1-texel cracks
    // between bench slats (e.g. ev3300) cannot seed false ghost shadows beneath furniture.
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

// Smoothly feathers static-receiver occlusion (shadow_receiver) inward from unoccluded shadow
// edges over a world-space distance proportional to the occluder's height above the surface.
// - Unoccluded shadows and standing characters next to furniture return 1.0 after the 5-tap halo.
// - Detached duplicate shadows deep under/behind furniture (e.g. a seated torso behind an open
//   bench) find no open-floor shadow within feather_world and return 0.0.
// - Continuous shadows crossing a furniture edge (e.g. legs hanging off a sofa) fade C1-smoothly
//   from 1.0 at the edge to 0.0 over feather_world, eliminating straight-line shadow cutoffs.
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
    // Plane-compensated depth slope across light-space UV so rays walking along a tilted floor
    // toward or away from the light compare against the floor's actual plane depth.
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

// The pixel's normal: the interpolated normal of its vertices brought to length 1, or none.
fn lit_normal(in: VertexOutputs) -> vec3f {
    let square = dot(in.normal.xyz, in.normal.xyz);
    if (in.normal.w < 0.75 || !(square > 1e-12)) {
        return vec3f(0.0);
    }
    return in.normal.xyz * inverseSqrt(square);
}

// What the tiles say of the texels that the filter of shadow_cover reads around uv in a layer, for a
// point at depth of the object owner. x: none shadows the point, each holding no caster nearer to the
// light than depth, or one of that object. y: some may hold a caster of that object, so that the
// filter must read the texels' owners. z: every one shadows the point, each holding a caster nearer
// than depth of another object. Read from the tile of uv, which describes the texels of its tile and
// of the tiles around it, when those texels, with one more on each side, lie there. When they do
// not, x and z are false and y is true for an owner.
// Returns vec4<bool>(lit, read, whole, need_floor_keep).
fn shadow_tiles_read(uv: vec2f, size: f32, spacing: f32, layer: u32, depth: f32, owner: u32, height: f32) -> vec4<bool> {
    let tiles_w = max(textureDimensions(shadow_tiles).x, 1u);
    let shift = firstTrailingBit(u32(size)) - firstTrailingBit(tiles_w);
    let tile = 1u << shift;
    let centre = uv * size - vec2f(0.5);
    let last = vec2f(size - 1.0);
    let middle = vec2u(clamp(floor(centre), vec2f(0.0), last)) >> vec2u(shift);
    let reach_s = 1.5 * spacing;
    if (reach_s + 2.0 > f32(tile)) {
        let reach = vec2f(reach_s);
        let lo = vec2u(clamp(floor(centre - reach) - vec2f(1.0), vec2f(0.0), last)) >> vec2u(shift);
        let hi = vec2u(clamp(floor(centre + reach) + vec2f(2.0), vec2f(0.0), last)) >> vec2u(shift);
        if (any(lo + vec2u(1u) < middle) || any(hi > middle + vec2u(1u))) {
            return vec4<bool>(false, true, false, true);
        }
    }
    // Without a caster in the tiles around the point is lit, as most are: asked first, for a phone reads one integer much
    // faster than the four floats of the depths.
    let casters = textureLoad(shadow_tile_owners, middle, layer, 0).r;
    if (casters == 0u) {
        return vec4<bool>(true, false, false, false);
    }
    let depths = textureLoad(shadow_tiles, middle, layer, 0);
    if (depth <= depths.x) {
        return vec4<bool>(true, false, false, false);
    }
    let own = owner != 0u && (casters == owner || casters == SHADOW_MIXED);
    var lit = owner != 0u && (casters == owner || casters == 0u);
    var whole = depth > depths.y && !own;
    var read = own;
    var need_floor = false;
    // Casters of several objects may stand on grounds the point lies below (shadow_floor_keep):
    // depths.zw hold the min and max caster ground heights in the 3x3 tile neighbourhood so
    // scenery pixels above every caster's floor fade still take the fast hardware-compare and
    // full-shadow early-out paths instead of reading shadow_owner per texel.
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

fn shadow_floor_keep_ground(ground: f32, height: f32) -> f32 {
    let below = (ground - height) * shadow.params.w;
    return 1.0 - smoothstep(shadow.fade.z, shadow.fade.z + shadow.fade.w, below);
}

// How much of the shadow of a caster of the object owner a receiver at height keeps: all of it down to
// fade.z below the object's ground (ZrGpuShadowReceive.floors of zr_gpu.h), none from fade.w lower
// still. The original's shadows lie on the ground their object stands on, never on a floor below it.
fn shadow_floor_keep(owner: u32, height: f32) -> f32 {
    if (owner == 0u || owner > SHADOW_FLOORS) {
        return 1.0;
    }
    let ground = shadow.floors[(owner - 1u) / 4u][(owner - 1u) % 4u];
    return shadow_floor_keep_ground(ground, height);
}

// The share of the shadow at the point p of a surface facing n, from 0 (lit) to 1: the
// first cascade that holds the point, read at 4 x 4 samples around it (texel.w texels apart, each a
// bilinear comparison of the 2 x 2 texels around it, weighted as a Gaussian), with the point moved
// along its normal by a part of a texel that grows as the surface turns away from the light and the
// depth moved toward the light by the cascade's bias. A texel whose caster is the receiver's own
// object (owner, 0 for none) counts as lit. The weighted share of the samples in a shadow, faded out
// toward the depth in the view where the shadows end. 0 outside every cascade.
fn shadow_cover(p: vec3f, n: vec3f, owner: u32) -> f32 {
    // Beside every caster, seen from the light: lit, as most of a picture is.
    let across = vec2f(dot(shadow.reach[0], vec4f(p, 1.0)), dot(shadow.reach[1], vec4f(p, 1.0)));
    if (abs(across.x) > 1.0 || abs(across.y) > 1.0) {
        return 0.0;
    }
    let cell = min(vec2u((across * 0.5 + 0.5) * 64.0), vec2u(63u));
    let word = cell.y * 2u + (cell.x >> 5u);
    if (((shadow.cells[word >> 2u][word & 3u] >> (cell.x & 31u)) & 1u) == 0u) {
        return 0.0;
    }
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
        let max_spacing = texel.w * SHADOW_PCSS_MAX_PENUMBRA;
        let margin = (1.5 * max_spacing + 2.0) / size;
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
        // No texel of the samples below shadows the point: it is lit. Where no texel can hold a caster
        // of the point's own object, the owners need not be read.
        let tiles = shadow_tiles_read(uv, size, max_spacing, k, depth, owner, p.y);
        if (tiles.x) {
            return 0.0;
        }
        let inv_size = 1.0 / size;
        // Suppress dynamic shadows that passed through a solid static-map surface (bench, table, wall)
        // onto another surface behind it along the light ray, feathering smoothly inward from any
        // adjacent unoccluded floor shadow so continuous limbs crossing furniture edges never show
        // a straight-line cutoff.
        var recv_keep = 1.0;
        if ((u32(shadow.direction.w) & (1u << k)) != 0u) {
            let inv_depth = texel.z / max(texel.x, 1e-6);
            let recv_margin = max(0.08 * shadow.fade.z, 2.0 * texel.x * (1.0 + turned / max(facing, 0.2))) * inv_depth;
            let recv_depth = depth - recv_margin;
            let halo = 1.5 * max_spacing * inv_size;
            recv_keep = shadow_receiver_keep(uv, depth, recv_depth, halo, k, size, inv_size, texel,
                                             inv_depth, n, facing);
            if (recv_keep <= 0.0) {
                return 0.0;
            }
        }
        let eff_weight = weight_scale * recv_keep;
        // Every texel of the samples below shadows the point: it lies in the shadow.
        if (tiles.z) {
            return eff_weight;
        }
        // PCSS blocker search over a compact 8-tap Vogel disk (2x2 gather per tap = 32 texels)
        // within the conservative tile halo: sharp shadows right at contact, smoothly softer
        // penumbra further from the caster, and an early-out when no blocker lies in the disk.
        var eff_spacing = texel.w;
        if (texel.w > 1e-4) {
            let search_radius = 1.5 * max_spacing;
            let search_base = uv * size - vec2f(0.5);
            var blocker_sum = 0.0;
            var blocker_count = 0.0;
            for (var b = 0; b < 8; b = b + 1) {
                let at = search_base + SHADOW_VOGEL[b] * search_radius;
                let point = (floor(at) + vec2f(1.0)) * inv_size;
                let stored = textureGather(shadow_map, shadow_sampler, point, k);
                let cmp = vec4f(depth) > stored;
                if (!any(cmp)) {
                    continue;
                }
                if (!tiles.y) {
                    let mask = select(vec4f(0.0), vec4f(1.0), cmp);
                    blocker_sum = blocker_sum + dot(stored, mask);
                    blocker_count = blocker_count + dot(mask, vec4f(1.0));
                } else {
                    let words = textureGather(0, shadow_owner, shadow_sampler, point, k);
                    if (!tiles.w) {
                        let valid = cmp & (vec4<bool>(owner == 0u) | (words != vec4u(owner)));
                        let mask = select(vec4f(0.0), vec4f(1.0), valid);
                        blocker_sum = blocker_sum + dot(stored, mask);
                        blocker_count = blocker_count + dot(mask, vec4f(1.0));
                    } else {
                        for (var c = 0; c < 4; c = c + 1) {
                            if (cmp[c] && (owner == 0u || words[c] != owner) && shadow_floor_keep(words[c], p.y) > 0.0) {
                                blocker_sum = blocker_sum + stored[c];
                                blocker_count = blocker_count + 1.0;
                            }
                        }
                    }
                }
            }
            if (blocker_count <= 0.0) {
                if (search_radius <= 2.5) {
                    return 0.0;
                }
                eff_spacing = texel.w * SHADOW_PCSS_MIN_PENUMBRA;
            } else {
                let avg_blocker = blocker_sum / blocker_count;
                // Physical blocker-to-receiver separation in resolution-normalized shadow texels:
                // texel.z = texel_world / cascade_depth, so (depth - avg_blocker) / texel.z cancels
                // cascade_depth and yields exact separation in shadow texels (invariant to near_side).
                let dz_texels = max(depth - avg_blocker, 0.0) / max(texel.z, 1e-6);
                let across = select(size, window.w, window.w > 0.0); // the texels of a whole cascade
                let penumbra = clamp(dz_texels * (2048.0 / across) * SHADOW_PCSS_LIGHT_SIZE,
                                     SHADOW_PCSS_MIN_PENUMBRA, SHADOW_PCSS_MAX_PENUMBRA);
                eff_spacing = texel.w * penumbra;
            }
        }
        var cover = 0.0;
        if (!tiles.y) {
            let step = eff_spacing * inv_size;
            for (var j = 0; j < 4; j = j + 1) {
                let wy = SHADOW_WEIGHTS[j];
                let oy = (f32(j) - 1.5) * step;
                for (var i = 0; i < 4; i = i + 1) {
                    let sample_uv = uv + vec2f((f32(i) - 1.5) * step, oy);
                    cover = cover + (SHADOW_WEIGHTS[i] * wy) *
                            textureSampleCompareLevel(shadow_map, shadow_compare, sample_uv, k, depth);
                }
            }
            return (cover / SHADOW_WEIGHT_TOTAL) * eff_weight;
        }
        let base_at = uv * size - vec2f(0.5);
        for (var j = 0; j < 4; j = j + 1) {
            let wy = SHADOW_WEIGHTS[j];
            let oy = (f32(j) - 1.5) * eff_spacing;
            for (var i = 0; i < 4; i = i + 1) {
                let at = base_at + vec2f((f32(i) - 1.5) * eff_spacing, oy);
                let corner = floor(at);
                // The 2 x 2 texels from corner on, gathered at the point they share: x (0, 1), y (1, 1),
                // z (1, 0) and w (0, 0).
                let point = (corner + vec2f(1.0)) * inv_size;
                let stored = textureGather(shadow_map, shadow_sampler, point, k);
                let cmp = vec4f(depth) > stored;
                if (!any(cmp)) {
                    continue;
                }
                let weight = SHADOW_WEIGHTS[i] * wy;
                let f = at - corner;
                let bilinear = vec4f((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));
                let words = textureGather(0, shadow_owner, shadow_sampler, point, k);
                if (!tiles.w) {
                    let mask = select(vec4f(0.0), vec4f(1.0), cmp & (vec4<bool>(owner == 0u) | (words != vec4u(owner))));
                    cover = cover + weight * dot(bilinear, mask);
                } else {
                    for (var c = 0; c < 4; c = c + 1) {
                        if (cmp[c] && (owner == 0u || words[c] != owner)) {
                            cover = cover + weight * bilinear[c] * shadow_floor_keep(words[c], p.y);
                        }
                    }
                }
            }
        }
        return (cover / SHADOW_WEIGHT_TOTAL) * eff_weight;
    }
    return 0.0;
}

// The key light's share of the light of record i's surface facing n (ZR_GPU_LIGHT_SHADOW_SHARE of
// zr_gpu.h), per lane: its term times its color and M over the three lights' times M plus the ambient.
// In the six-light program (LIGHT_SIX_SPLIT) its term times its color over the six lights' and the
// split ambient, as lit_rgb sums them: the lights there are not multiplied by M.
fn key_share(i: u32, n: vec3f) -> vec3f {
    let w = vec3f(max(dot(n, lighting[i].direction[0].xyz), 0.0), max(dot(n, lighting[i].direction[1].xyz), 0.0),
                  max(dot(n, lighting[i].direction[2].xyz), 0.0));
    var m = lighting[i].material.rgb;
    let sum = (w.x * lighting[i].color[0].rgb + w.y * lighting[i].color[1].rgb) + w.z * lighting[i].color[2].rgb;
    var all = sum * m + lighting[i].ambient.rgb;
    if ((lighting[i].modes.y & LIGHT_SIX_SPLIT) != 0u) {
        let v = vec3f(max(dot(n, lighting[i].direction_more[0].xyz), 0.0),
                      max(dot(n, lighting[i].direction_more[1].xyz), 0.0),
                      max(dot(n, lighting[i].direction_more[2].xyz), 0.0));
        let h = (dot(n, lighting[i].split_axis.xyz) + 1.0) * 0.5;
        let upper = ((v.x * lighting[i].color_more[0].rgb + v.y * lighting[i].color_more[1].rgb) +
                     v.z * lighting[i].color_more[2].rgb) + h * lighting[i].ambient.rgb;
        m = vec3f(1.0);
        all = upper + sum + (1.0 - h) * lighting[i].ambient_lower.rgb;
    }
    // The field program (LIGHT_FIELD): the three lights and the ambient, without M.
    if ((lighting[i].modes.y & LIGHT_FIELD) != 0u) {
        m = vec3f(1.0);
        all = sum + lighting[i].ambient.rgb;
    }
    let key = w[min(lighting[i].shadow.y, 2u)] * lighting[i].color[min(lighting[i].shadow.y, 2u)].rgb * m;
    return select(vec3f(0.0), clamp(key / max(all, vec3f(1e-6)), vec3f(0.0), vec3f(1.0)), all > vec3f(0.0));
}

// The red, green and blue of the draw's program at one pixel, before the clamp, with optional
// specular occlusion multiplier (1.0 when unoccluded).
fn lit_rgb_occ(i: u32, n: vec3f, p: vec3f, c: vec3f, spec_occ: f32) -> vec3f {
    let program = lighting[i].modes.x;
    let flags = lighting[i].modes.y;
    // P.
    var points = vec3f(0.0);
    if ((flags & LIGHT_POINTS) != 0u) {
        var weight = vec3f(0.0);
        for (var k = 0u; k < min(lighting[i].modes.z, 3u); k = k + 1u) {
            let o = lighting[i].point_position[k].xyz - p;
            let square = dot(o, o);
            let d = max(dot(o, n), 0.0);
            if (square > 0.0) {
                weight[k] = d / square;
            }
        }
        points = ((weight.x * lighting[i].point_color[0].rgb + weight.y * lighting[i].point_color[1].rgb) +
                  weight.z * lighting[i].point_color[2].rgb) * lighting[i].material.w;
    }
    // D.
    let w = vec3f(max(dot(n, lighting[i].direction[0].xyz), 0.0), max(dot(n, lighting[i].direction[1].xyz), 0.0),
                  max(dot(n, lighting[i].direction[2].xyz), 0.0));
    let sum = (w.x * lighting[i].color[0].rgb + w.y * lighting[i].color[1].rgb) + w.z * lighting[i].color[2].rgb;
    var diffuse = sum * lighting[i].material.rgb + lighting[i].ambient.rgb;
    if ((flags & LIGHT_SIX_SPLIT) != 0u) {
        // The six lights and the split ambient: the lights 3 to 5 with the upper ambient times h, the
        // lights 0 to 2 with the lower ambient times 1 - h. A pixel without a normal has h = 1/2.
        let v = vec3f(max(dot(n, lighting[i].direction_more[0].xyz), 0.0),
                      max(dot(n, lighting[i].direction_more[1].xyz), 0.0),
                      max(dot(n, lighting[i].direction_more[2].xyz), 0.0));
        let h = (dot(n, lighting[i].split_axis.xyz) + 1.0) * 0.5;
        let upper = ((v.x * lighting[i].color_more[0].rgb + v.y * lighting[i].color_more[1].rgb) +
                     v.z * lighting[i].color_more[2].rgb) + h * lighting[i].ambient.rgb;
        let lower = sum + (1.0 - h) * lighting[i].ambient_lower.rgb;
        if (program == LIGHT_PROGRAM_LIGHT) {
            return (upper * c + points) + lower * c;
        }
        diffuse = upper + lower;
    }
    // The field program: D = W + A without M, no point lights (the record has none).
    if ((flags & LIGHT_FIELD) != 0u) {
        diffuse = sum + lighting[i].ambient.rgb;
    }
    if (program == LIGHT_PROGRAM_LIGHT) {
        return points + diffuse * c;
    }
    // m and H.
    let t = lighting[i].camera.xyz - p;
    let square = dot(t, t);
    var r = 0.0;
    if (square > 0.0) {
        r = inverseSqrt(square);
    }
    let along = dot(n, t);
    let a = n * along;
    let m = (a * r + a * r) - t * r;
    var power = vec3f(max(dot(m, lighting[i].direction[0].xyz), 0.0),
                      max(dot(m, lighting[i].direction[1].xyz), 0.0),
                      max(dot(m, lighting[i].direction[2].xyz), 0.0));
    let spec_steps = lighting[i].modes.w;
    for (var step = 0u; step < spec_steps; step = step + 1u) {
        power = power * power;
    }
    let shine = ((power.x * lighting[i].color[0].rgb + power.y * lighting[i].color[1].rgb) +
                 power.z * lighting[i].color[2].rgb) * spec_occ;
    let s = lighting[i].specular.rgb;
    let hdr = (draw_flags_w() & 8u) != 0u;
    if ((flags & (LIGHT_SIX_SPLIT | LIGHT_FIELD)) != 0u && program == LIGHT_PROGRAM_HIGHLIGHT) {
        // The highlight routine of the six-light program: ((H (c S)) + P) + min(L c + U c, 255).
        let base_lit = select(min(diffuse * c, vec3f(255.0)), diffuse * c, hdr);
        return (shine * (c * s) + points) + base_lit;
    }
    let front = (flags & LIGHT_FRONT) != 0u;
    let add_rigid = (flags & LIGHT_ADD_RIGID) != 0u;
    if (program == LIGHT_PROGRAM_HIGHLIGHT_STRIP) {
        if (front) {
            return shine * lighting[i].specular_color.rgb * 128.0;
        }
        if (add_rigid) {
            return (shine * s) * c;
        }
        return shine * (c * s);
    }
    if (front) {
        if (program == LIGHT_PROGRAM_TWO_STRIPS) {
            return points + diffuse * c;
        }
        let spec_term = select(min(shine * s, vec3f(1.0)), shine * s, hdr);
        return (points + spec_term * 128.0) + diffuse * c;
    }
    if (add_rigid && program == LIGHT_PROGRAM_HIGHLIGHT) {
        let diff_term = select(min(diffuse, vec3f(1.0)), diffuse, hdr);
        return (points + shine * s * c) + diff_term * c;
    }
    if (add_rigid && program == LIGHT_PROGRAM_REFLECTION) {
        let lit = min(min(diffuse * c, vec3f(255.0)), vec3f(128.0));
        let spec_term = select(min(shine * s, vec3f(1.0)), shine * s, hdr);
        return (points + spec_term * 128.0) + lit;
    }
    if (program == LIGHT_PROGRAM_TWO_STRIPS) {
        return points + diffuse * c;
    }
    // The highlight and reflection programs of ENV, PLAIN and ADD_ENV.
    let lit = select(min(diffuse * c, vec3f(255.0)), diffuse * c, hdr);
    var shined = shine * s * c;
    if (program == LIGHT_PROGRAM_REFLECTION) {
        shined = shine * s * 128.0;
    }
    if ((flags & LIGHT_ADD_SKINNED) != 0u) {
        return (points + shined) + lit;
    }
    return lit + shined;
}

fn lit_rgb(i: u32, n: vec3f, p: vec3f, c: vec3f) -> vec3f {
    return lit_rgb_occ(i, n, p, c, 1.0);
}

// The vertex data of draw_color with the color of the pixel's light in place of the vertices', and
// that of the second layer's light where the second layer has a record of its own, attenuating
// specular terms by spec_occ when ambient occlusion is active.
fn lit_vertex_occ(in: VertexOutputs, n: vec3f, spec_occ: f32) -> VertexOut {
    var rgb = in.color.rgb * 255.0;
    let lit_first = lighting[draw.light.x].modes.x != LIGHT_PROGRAM_SHADE;
    let lit_second = SECOND_LAYER && draw.light.z != 0u;
    var color2 = in.color2;
    if (lit_first || lit_second) {
        let hdr = (draw_flags_w() & 8u) != 0u;
        let c = in.base.rgb * 255.0;
        if (lit_first) {
            let v1 = lit_rgb_occ(draw.light.x, n, in.world, c, spec_occ);
            rgb = select(clamp(v1, vec3f(0.0), vec3f(255.0)), max(v1, vec3f(0.0)), hdr);
        }
        if (lit_second) {
            let v2 = lit_rgb_occ(draw.light.z - 1u, n, in.world, c, spec_occ);
            let rgb2 = select(clamp(v2, vec3f(0.0), vec3f(255.0)), max(v2, vec3f(0.0)), hdr);
            color2 = vec4f(rgb2 / 255.0, in.color2.a);
        }
    }
    let color = vec4f(rgb / 255.0, in.color.a);
    return VertexOut(in.position, in.uv, color, in.fog, in.uv2, color2, in.fog2, in.q);
}

fn lit_vertex_n(in: VertexOutputs, n: vec3f) -> VertexOut {
    return lit_vertex_occ(in, n, 1.0);
}

fn lit_vertex(in: VertexOutputs) -> VertexOut {
    return lit_vertex_n(in, lit_normal(in));
}

struct LitShades {
    shade: vec3f,
    shade2: vec3f,
}

// The shadow attenuation of a surviving lit pixel (LIGHT_SHADOW) looked up at the surface's
// geometric normal (to avoid normal-map shadow acne) with key_share evaluated at shading_n:
// 1 - c d, with c the shadow's cover and d the darkness, or with the key light's share s
// 1 - c d s (LIGHT_SHADOW_SHARE).
fn lit_shades_geom(in: VertexOutputs, plane: vec3f, geo_n: vec3f, shading_n: vec3f) -> LitShades {
    let idx = draw.light.x;
    let modes_y = lighting[idx].modes.y;
    // The second layer's record, when it has one: its light is shaded by the same shadow.
    var second_shadow = false;
    if (SECOND_LAYER && draw.light.z != 0u) {
        second_shadow = (lighting[draw.light.z - 1u].modes.y & LIGHT_SHADOW) != 0u;
    }
    if (((modes_y & LIGHT_SHADOW) == 0u && !second_shadow) || shadow.params.x <= 0.0 || shadow.params.y < 1.0) {
        return LitShades(vec3f(1.0), vec3f(1.0));
    }
    var n = geo_n;
    let square = dot(plane, plane);
    if (dot(n, n) == 0.0 && square > 0.0 && square < 3.0e38) {
        n = plane * inverseSqrt(square);
    }
    let sn = select(n, shading_n, dot(shading_n, shading_n) > 1e-12);
    let owner = select(lighting[max(draw.light.z, 1u) - 1u].shadow.x, lighting[idx].shadow.x,
                       (modes_y & LIGHT_SHADOW) != 0u);
    let cover = shadow_cover(in.world, n, owner) * shadow.params.x;
    // Where no shadow covers the point, 1 - 0 s is 1 whatever the share (a number from 0 to 1): it is
    // not computed.
    var shade = vec3f(1.0);
    if ((modes_y & LIGHT_SHADOW) != 0u) {
        var share = vec3f(1.0);
        if ((modes_y & LIGHT_SHADOW_SHARE) != 0u && cover != 0.0) {
            share = key_share(idx, sn);
        }
        shade = vec3f(1.0) - cover * share;
    }
    var shade2 = vec3f(1.0);
    if (second_shadow) {
        var share = vec3f(1.0);
        if ((lighting[draw.light.z - 1u].modes.y & LIGHT_SHADOW_SHARE) != 0u && cover != 0.0) {
            share = key_share(draw.light.z - 1u, sn);
        }
        shade2 = vec3f(1.0) - cover * share;
    }
    return LitShades(shade, shade2);
}

fn lit_shades_n(in: VertexOutputs, plane: vec3f, lit_n: vec3f) -> LitShades {
    return lit_shades_geom(in, plane, lit_n, lit_n);
}

fn lit_shades(in: VertexOutputs, plane: vec3f) -> LitShades {
    return lit_shades_n(in, plane, lit_normal(in));
}

// ---- Physically-Based Material Shading (video.materials = pbr) ----

const PBR_PI: f32 = 3.14159265;
const PBR_SSS_RIM_TINT: vec3f = vec3f(0.08, 0.028, 0.012);
const PBR_SKIN_WRAP: vec3f = vec3f(0.18, 0.08, 0.03);
const PBR_SKIN_INV_WRAP_DENOM: vec3f = vec3f(
    1.0 / (1.18 * (1.0 + 0.18 * 0.55)),
    1.0 / (1.08 * (1.0 + 0.08 * 0.55)),
    1.0 / (1.03 * (1.0 + 0.03 * 0.55)),
);

struct GgxPrep {
    a2_m1: f32,
    d_vis_scale: f32,
    k: f32,
    one_m_k: f32,
}

fn ggx_prepare(roughness: f32, ndotv: f32) -> GgxPrep {
    let alpha = max(roughness * roughness, 0.015);
    let a2 = alpha * alpha;
    let d_peak = 1.0 / max(PBR_PI * a2, 1e-5);
    let d_cap = mix(1.0, 5.5, 1.0 - clamp(roughness, 0.0, 1.0));
    let d_scale = a2 * (d_cap / max(d_peak, d_cap));
    let r = roughness + 1.0;
    let k = (r * r) * 0.125;
    let one_m_k = 1.0 - k;
    let inv_4_vis_v = 0.25 / max(ndotv * one_m_k + k, 1e-5);
    return GgxPrep(a2 - 1.0, (d_scale / PBR_PI) * inv_4_vis_v, k, one_m_k);
}

fn fresnel_schlick(cos_theta: f32, f0: vec3f) -> vec3f {
    let x = clamp(1.0 - cos_theta, 0.0, 1.0);
    let x2 = x * x;
    return f0 + (vec3f(1.0) - f0) * (x2 * x2 * x);
}

// Cook-Torrance GGX specular BRDF * NdotL for one unit light direction L using hoisted per-pixel
// roughness/view invariants (single division per light via cancelled Smith-Schlick G / 4*NdotV*NdotL).
fn ggx_spec_light_pre(n: vec3f, v: vec3f, l: vec3f, ndotl: f32, f0: vec3f, gp: GgxPrep) -> vec3f {
    let h_raw = v + l;
    let h_sq = dot(h_raw, h_raw);
    if (h_sq <= 1e-12) {
        return vec3f(0.0);
    }
    let h = h_raw * inverseSqrt(h_sq);
    let ndoth = max(dot(n, h), 0.0);
    let vdoth = max(dot(v, h), 0.0);
    let d_den = ndoth * ndoth * gp.a2_m1 + 1.0;
    let denom = max(d_den * d_den, 1e-5 / PBR_PI) * max(ndotl * gp.one_m_k + gp.k, 1e-5);
    let f = fresnel_schlick(vdoth, f0);
    return (gp.d_vis_scale * ndotl / denom) * f;
}

// Soft skin-tone mask (0..1) for dynamically lit non-metallic character surfaces (in.base.a > 0.75).
fn skin_likelihood(albedo: vec3f, base_a: f32, metallic: f32) -> f32 {
    if (base_a <= 0.75 || metallic > 0.25) {
        return 0.0;
    }
    let r = albedo.r;
    let g = albedo.g;
    let b = albedo.b;
    let rg = smoothstep(0.02, 0.14, r - g);
    let gb = smoothstep(0.01, 0.12, g - b);
    let not_crimson = 1.0 - smoothstep(0.28, 0.48, r - g);
    let not_yellow = 1.0 - smoothstep(0.22, 0.36, g - b);
    let not_dark = smoothstep(0.18, 0.36, r);
    let not_white = 1.0 - smoothstep(0.88, 0.98, b);
    let non_metal = 1.0 - smoothstep(0.08, 0.25, metallic);
    return rg * gb * not_crimson * not_yellow * not_dark * not_white * non_metal;
}

// Pre-integrated energy-conserving warm wrap diffuse across the shadow terminator for character skin SSS.
fn skin_diffuse_term(ndotl_raw: f32, skin: f32) -> vec3f {
    let lambert = max(ndotl_raw, 0.0);
    if (skin <= 0.0) {
        return vec3f(lambert);
    }
    // Normalize wrap so lit faces stay at exact classic exposure while gently softening the terminator.
    let wrapped = max((vec3f(ndotl_raw) + PBR_SKIN_WRAP) * PBR_SKIN_INV_WRAP_DENOM, vec3f(0.0));
    let band = exp(-ndotl_raw * ndotl_raw * 9.0) * 0.045;
    let sss = wrapped + vec3f(band, band * 0.30, band * 0.10);
    return mix(vec3f(lambert), sss, skin);
}

struct PbrMaterial {
    roughness: f32,
    metallic: f32,
    skin: f32,
}

// Auto-derives physical roughness and metallic from PS2 lighting parameters (specular color,
// squarings, program, reflection strip share) and overrides with companion _r/_m maps when present.
fn pbr_derive_material(i: u32, albedo: vec3f, base_a: f32, rmh: vec4f, rmh_flags: u32) -> PbrMaterial {
    let program = lighting[i].modes.x;
    let flags = lighting[i].modes.y;
    let s = select(lighting[i].specular.rgb, lighting[i].specular_color.rgb,
                   program == LIGHT_PROGRAM_HIGHLIGHT_STRIP && (flags & LIGHT_FRONT) != 0u);
    let reflect_share = f32(draw.light.w & 255u) / 255.0;
    var rough = select(0.85, 0.78, base_a > 0.5);
    var metal = 0.0;
    if (program == LIGHT_PROGRAM_HIGHLIGHT || program == LIGHT_PROGRAM_REFLECTION ||
        program == LIGHT_PROGRAM_HIGHLIGHT_STRIP) {
        let phong_n = f32(1u << min(lighting[i].modes.w, 8u));
        rough = clamp(sqrt(2.0 / (phong_n + 2.0)), 0.16, 0.88);
        let spec_peak = max(max(s.r, s.g), s.b);
        rough = mix(min(rough + 0.18, 0.90), rough, clamp(spec_peak, 0.0, 1.0));
        if (program == LIGHT_PROGRAM_REFLECTION) {
            rough = min(rough, mix(0.62, 0.34, reflect_share));
            metal = clamp(0.35 + 0.45 * reflect_share, 0.35, 0.80);
        } else {
            let gloss = clamp((0.55 - rough) / 0.40, 0.0, 1.0);
            let spec_factor = smoothstep(0.35, 1.15, spec_peak);
            metal = clamp(max(spec_factor * gloss * 0.72, reflect_share * 0.80), 0.0, 0.85);
        }
    } else if (reflect_share > 0.0) {
        rough = mix(rough, 0.15, clamp(reflect_share * 1.35, 0.0, 1.0));
        if (reflect_share > 0.05) {
            metal = clamp(smoothstep(0.15, 0.75, reflect_share) * 0.75, 0.0, 0.85);
        }
    }
    rough = clamp(rough, 0.15, 0.92);
    let has_r = (rmh_flags & PBR_RMH_HAS_ROUGHNESS) != 0u;
    let has_m = (rmh_flags & PBR_RMH_HAS_METALLIC) != 0u;
    if (has_r) {
        rough = clamp(rmh.r, 0.04, 1.0);
    }
    if (has_m) {
        metal = clamp(rmh.g, 0.0, 1.0);
    }
    let skin = skin_likelihood(albedo, base_a, metal);
    if (skin > 0.0) {
        if (!has_m) {
            metal = metal * (1.0 - skin);
        }
        if (!has_r) {
            rough = mix(rough, 0.54, skin * 0.75);
        }
    }
    return PbrMaterial(rough, metal, skin);
}

struct LitPbrResult {
    diffuse: vec3f, // on 0..255 scale, to be modulated by texture in layer_color
    spec: vec3f,    // on 0..255 scale, added post-modulation (not multiplied by diffuse texel)
}

// Physically-based lighting evaluation (energy-conserving GGX specular + skin SSS + metallic F0)
// calibrated to preserve Xenosaga's exposure and artistic palette.
fn lit_pbr(i: u32, n: vec3f, p: vec3f, c: vec3f, albedo: vec3f, mat: PbrMaterial) -> LitPbrResult {
    let program = lighting[i].modes.x;
    let flags = lighting[i].modes.y;
    let hdr = (draw_flags_w() & 8u) != 0u;
    let has_n = dot(n, n) > 1e-12;
    if (!has_n) {
        if (program == LIGHT_PROGRAM_HIGHLIGHT_STRIP) {
            return LitPbrResult(vec3f(0.0), vec3f(0.0));
        }
        var amb_ref = lighting[i].ambient.rgb;
        if ((flags & LIGHT_SIX_SPLIT) != 0u) {
            amb_ref = 0.5 * lighting[i].ambient.rgb + 0.5 * lighting[i].ambient_lower.rgb;
        }
        return LitPbrResult(amb_ref * c, vec3f(0.0));
    }
    let t = lighting[i].camera.xyz - p;
    let t_sq = dot(t, t);
    let v = select(n, t * inverseSqrt(t_sq), t_sq > 1e-12);
    let ndotv = clamp(dot(n, v), 0.001, 1.0);
    let dielec_f0 = mix(0.04, 0.028, mat.skin);
    let f0 = mix(vec3f(dielec_f0), max(albedo, vec3f(0.04)), mat.metallic);

    // Specular tint preserves artistic highlight coloring on dielectrics while metals tint via F0.
    let front = (flags & LIGHT_FRONT) != 0u;
    let s = select(lighting[i].specular.rgb, lighting[i].specular_color.rgb,
                   program == LIGHT_PROGRAM_HIGHLIGHT_STRIP && front);
    let spec_peak = max(max(s.r, s.g), s.b);
    let spec_tint = select(vec3f(1.0), mix(clamp(s / max(spec_peak, 1e-4), vec3f(0.0), vec3f(1.0)), vec3f(1.0), mat.metallic),
                           spec_peak > 1e-3);
    let has_spec_program = program == LIGHT_PROGRAM_HIGHLIGHT || program == LIGHT_PROGRAM_REFLECTION ||
                           program == LIGHT_PROGRAM_HIGHLIGHT_STRIP;
    var spec_gain = 0.0;
    if (program == LIGHT_PROGRAM_HIGHLIGHT_STRIP) {
        spec_gain = select(0.0, max(spec_peak, 0.5) * 1.15, spec_peak > 1e-3);
    } else if (program == LIGHT_PROGRAM_REFLECTION) {
        spec_gain = mix(0.45, 0.90, clamp(spec_peak, 0.0, 1.0));
    } else if (has_spec_program) {
        spec_gain = mix(0.55, 1.05, clamp(spec_peak, 0.0, 1.0));
    } else if (program != LIGHT_PROGRAM_TWO_STRIPS) {
        // Subtle dielectric/metallic GGX sheen on standard lit surfaces (subdued on matte cloth/skin
        // so Ep1/Ep2/Ep3 characters keep exact classic brightness without looking glossy).
        spec_gain = mix(0.10, 0.85, mat.metallic) * (1.0 - 0.55 * mat.skin);
    }

    // Point lights (diffuse + GGX specular).
    let spec_scale = spec_tint * spec_gain;
    let gp = ggx_prepare(mat.roughness, ndotv);
    let rim = 1.0 - ndotv;
    let sss_rim_scale = (rim * rim) * PBR_SSS_RIM_TINT * mat.skin;

    var points_diff = vec3f(0.0);
    var spec_accum = vec3f(0.0);
    if ((flags & LIGHT_POINTS) != 0u) {
        for (var k = 0u; k < min(lighting[i].modes.z, 3u); k = k + 1u) {
            let p_base = lighting[i].point_color[k].rgb;
            if (!any(p_base > vec3f(0.0))) {
                continue;
            }
            let o = lighting[i].point_position[k].xyz - p;
            let sq = dot(o, o);
            if (sq > 1e-8) {
                let inv_len = inverseSqrt(sq);
                let l_dir = o * inv_len;
                let atten = inv_len * lighting[i].material.w;
                let ndotl_raw = dot(n, l_dir);
                let d_term = skin_diffuse_term(ndotl_raw, mat.skin);
                let p_col = p_base * atten;
                points_diff = points_diff + d_term * p_col;
                if (spec_gain > 0.0 && ndotl_raw > 0.0) {
                    spec_accum = spec_accum + ggx_spec_light_pre(n, v, l_dir, ndotl_raw, f0, gp) *
                                              (p_col * (1.0 / 128.0)) * spec_scale;
                }
            }
        }
    }

    // Directional lights 0..2 (with skin SSS wrap, backlit rim, and GGX specular).
    var dir_sum = vec3f(0.0);
    var sss_rim = vec3f(0.0);
    for (var k = 0u; k < 3u; k = k + 1u) {
        let l_col = lighting[i].color[k].rgb;
        if (!any(l_col > vec3f(0.0))) {
            continue;
        }
        let l_dir = lighting[i].direction[k].xyz;
        if (dot(l_dir, l_dir) > 1e-8) {
            let ndotl_raw = dot(n, l_dir);
            dir_sum = dir_sum + skin_diffuse_term(ndotl_raw, mat.skin) * l_col;
            if (spec_gain > 0.0 && ndotl_raw > 0.0) {
                spec_accum = spec_accum + ggx_spec_light_pre(n, v, l_dir, ndotl_raw, f0, gp) *
                                          l_col * spec_scale;
            }
            if (mat.skin > 0.0) {
                let b = clamp(dot(v, -l_dir + n * 0.35), 0.0, 1.0);
                sss_rim = sss_rim + l_col * (b * b * b) * sss_rim_scale;
            }
        }
    }

    // Energy conservation on metals: shift a small portion of direct energy from diffuse toward
    // specular while retaining the original's exposure without an IBL cubemap.
    let kd_direct = 1.0 - 0.12 * mat.metallic;
    let mat_col = lighting[i].material.rgb;
    var diffuse = dir_sum * mat_col * kd_direct + lighting[i].ambient.rgb;
    var amb_ref = lighting[i].ambient.rgb;

    if ((flags & LIGHT_SIX_SPLIT) != 0u) {
        var upper_dir = vec3f(0.0);
        for (var k = 0u; k < 3u; k = k + 1u) {
            let l_col = lighting[i].color_more[k].rgb;
            if (!any(l_col > vec3f(0.0))) {
                continue;
            }
            let l_dir = lighting[i].direction_more[k].xyz;
            if (dot(l_dir, l_dir) > 1e-8) {
                let ndotl_raw = dot(n, l_dir);
                upper_dir = upper_dir + skin_diffuse_term(ndotl_raw, mat.skin) * l_col;
                if (spec_gain > 0.0 && ndotl_raw > 0.0) {
                    spec_accum = spec_accum + ggx_spec_light_pre(n, v, l_dir, ndotl_raw, f0, gp) *
                                              l_col * spec_scale;
                }
                if (mat.skin > 0.0) {
                    let b = clamp(dot(v, -l_dir + n * 0.35), 0.0, 1.0);
                    sss_rim = sss_rim + l_col * (b * b * b) * sss_rim_scale;
                }
            }
        }
        let h = (dot(n, lighting[i].split_axis.xyz) + 1.0) * 0.5;
        amb_ref = h * lighting[i].ambient.rgb + (1.0 - h) * lighting[i].ambient_lower.rgb;
        diffuse = (upper_dir + dir_sum) * kd_direct + amb_ref;
    } else if ((flags & LIGHT_FIELD) != 0u) {
        diffuse = dir_sum * kd_direct + lighting[i].ambient.rgb;
    }

    if (program == LIGHT_PROGRAM_HIGHLIGHT_STRIP) {
        var strip_spec = spec_accum * 255.0;
        if (!hdr) {
            strip_spec = min(strip_spec, vec3f(255.0));
        }
        return LitPbrResult(strip_spec, vec3f(0.0));
    }

    // Grazing Fresnel ambient sheen for smooth metals and plastics (subdued on rough cloth/skin).
    let fresnel_env = fresnel_schlick(ndotv, f0) * amb_ref * (1.0 - mat.roughness) *
                      mix(0.08, 0.45, mat.metallic);
    var spec_rgb = (spec_accum + fresnel_env + sss_rim) * 255.0;
    if (!hdr) {
        spec_rgb = min(spec_rgb, vec3f(255.0));
    }

    let diff_rgb = points_diff * kd_direct + diffuse * c;
    return LitPbrResult(diff_rgb, spec_rgb);
}

struct LitSurface {
    uv: vec2f,
    texel: vec4f,
    n: vec3f,
    geo_n: vec3f,
    albedo: vec3f,
    roughness: f32,
    metallic: f32,
    skin: f32,
    rmh: vec4f,
    rmh_flags: u32,
}

// Prepares POM-adjusted UV, diffuse texel, normal-mapped world normal, and PBR
// material parameters once per fragment for fs_lit, fs_lit_occlude, and lit fs_outputs.
fn lit_prepare_surface(in: VertexOutputs, dpdx_w: vec3f, dpdy_w: vec3f, duv_dx: vec2f, duv_dy: vec2f,
                       dz_dx: f32, dz_dy: f32, facing: vec3f) -> LitSurface {
    let fw = draw_flags_w();
    let tex_flag = draw_textured();
    let has_rmh = (fw & DRAW_FLAG_HAS_PBR_RMH) != 0u && tex_flag != 0u;
    let has_norm = (fw & DRAW_FLAG_HAS_NORMAL_MAP) != 0u && tex_flag != 0u;
    let pbr = (fw & DRAW_FLAG_PBR) != 0u;
    let geo_n = lit_normal(in);
    let has_geo = dot(geo_n, geo_n) > 1e-12;
    let frame_n = select(surface_world_normal(in, facing), geo_n, has_geo);
    if (!has_rmh && !has_norm && !pbr) {
        return LitSurface(in.uv, texel_of(in.uv, in.position.w), frame_n, geo_n, vec3f(0.0), 0.0, 0.0, 0.0,
                          vec4f(1.0, 0.0, 1.0, 0.0), 0u);
    }
    var uv = in.uv;
    var rmh = vec4f(1.0, 0.0, 1.0, 0.0);
    var rmh_flags = 0u;
    var texel: vec4f;
    var n = frame_n;
    if (!has_rmh && !has_norm) {
        // Fast path for vanilla PBR draws with no companion normal/RMH texture maps.
        texel = texel_of(uv, in.position.w);
    } else {
        var tbn = mat3x3f(vec3f(0.0), vec3f(0.0), frame_n);
        if (dot(frame_n, frame_n) > 1e-12) {
            tbn = cotangent_frame(frame_n, dpdx_w, dpdy_w, duv_dx, duv_dy);
        }
        if (has_rmh) {
            rmh = textureSampleGrad(pbr_rmh_tex, samp, uv, duv_dx, duv_dy);
            let u_rmh_flags = draw_rmh_flags();
            rmh_flags = select(u32(round(rmh.a * 255.0)), u_rmh_flags, u_rmh_flags != 0u);
            if ((rmh_flags & PBR_RMH_HAS_HEIGHT) != 0u && dot(frame_n, frame_n) > 1e-12) {
                let cam = lighting[draw.light.x].camera;
                var view_dir = approx_view_dir(dpdx_w, dpdy_w, dz_dx, dz_dy, frame_n);
                if (cam.w > 0.5) {
                    let to_cam = cam.xyz - in.world;
                    let sq = dot(to_cam, to_cam);
                    if (sq > 1e-12) {
                        view_dir = to_cam * inverseSqrt(sq);
                    }
                }
                uv = pom_uv(uv, view_dir, tbn, duv_dx, duv_dy);
                rmh = textureSampleGrad(pbr_rmh_tex, samp, uv, duv_dx, duv_dy);
            }
            texel = texel_of_grad(uv, in.position.w, duv_dx, duv_dy);
        } else {
            texel = texel_of(uv, in.position.w);
        }
        if (has_norm) {
            n = perturb_world_normal(frame_n, tbn, uv, duv_dx, duv_dy);
        }
    }
    let idx = draw.light.x;
    var albedo = clamp(in.base.rgb * (255.0 / 128.0), vec3f(0.0), vec3f(1.0));
    if (tex_flag != 0u) {
        if (draw_tfx() == 1u) {
            albedo = texel.rgb;
        } else {
            albedo = clamp(texel.rgb * (in.base.rgb * (255.0 / 128.0)), vec3f(0.0), vec3f(1.0));
        }
    }
    var rough = 0.0;
    var metal = 0.0;
    var skin = 0.0;
    if (pbr) {
        var mat_idx = idx;
        if (SECOND_LAYER && draw.light.z != 0u && lighting[idx].modes.x == LIGHT_PROGRAM_TWO_STRIPS) {
            mat_idx = draw.light.z - 1u;
        }
        let mat = pbr_derive_material(mat_idx, albedo, in.base.a, rmh, rmh_flags);
        rough = mat.roughness;
        metal = mat.metallic;
        skin = mat.skin;
    } else if ((rmh_flags & PBR_RMH_HAS_ROUGHNESS) != 0u) {
        rough = clamp(rmh.r, 0.04, 1.0);
    }
    return LitSurface(uv, texel, n, geo_n, albedo, rough, metal, skin, rmh, rmh_flags);
}

// Finished color of a lit fragment with pre-prepared surface data, optional post-occlusion AO, and
// physically-based specular occlusion in crevices.
fn lit_color_surf_occ(in: VertexOutputs, surf: LitSurface, plane: vec3f, occ: vec3f) -> vec4f {
    if (DISCARDS && !SECOND_LAYER && draw_alpha_aa() == 0u) {
        discard_check_early(in.color.a, surf.texel);
    }
    let fw = draw_flags_w();
    let pbr = (fw & DRAW_FLAG_PBR) != 0u;
    let hdr = (fw & 8u) != 0u;
    let whole = (fw & 4u) != 0u;
    let idx = draw.light.x;
    let program = lighting[idx].modes.x;
    let lit_first = program != LIGHT_PROGRAM_SHADE;
    let lit_second = SECOND_LAYER && draw.light.z != 0u;
    let has_norm_map = (fw & DRAW_FLAG_HAS_NORMAL_MAP) != 0u && draw_textured() != 0u;
    // Keep zero normal for vertices that carried no normal unless an explicit normal map was supplied.
    let shade_n = select(vec3f(0.0), surf.n, dot(surf.geo_n, surf.geo_n) > 1e-12 || has_norm_map);
    let ao = clamp(dot(occ, vec3f(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
    let ao_spec = clamp(ao * ao * 1.15, 0.0, 1.0);
    let spec_extra = select(1.0, select(0.0, min(ao_spec / max(ao, 1e-4), 1.0), ao > 1e-4), ao < 0.999);

    var rgb = in.color.rgb * 255.0;
    var color2 = in.color2;
    var pbr_spec = vec3f(0.0);
    if (lit_first || lit_second) {
        let c = in.base.rgb * 255.0;
        let mat = PbrMaterial(surf.roughness, surf.metallic, surf.skin);
        if (lit_first) {
            if (pbr) {
                let res = lit_pbr(idx, shade_n, in.world, c, surf.albedo, mat);
                rgb = select(clamp(res.diffuse, vec3f(0.0), vec3f(255.0)), max(res.diffuse, vec3f(0.0)), hdr);
                if (program != LIGHT_PROGRAM_HIGHLIGHT_STRIP && draw_tfx() != 1u) {
                    pbr_spec = res.spec * spec_extra;
                }
            } else {
                let v1 = lit_rgb_occ(idx, shade_n, in.world, c, spec_extra);
                rgb = select(clamp(v1, vec3f(0.0), vec3f(255.0)), max(v1, vec3f(0.0)), hdr);
            }
        }
        if (lit_second) {
            let idx2 = draw.light.z - 1u;
            if (pbr) {
                let mat2 = pbr_derive_material(idx2, surf.albedo, in.base.a, surf.rmh, surf.rmh_flags);
                let res2 = lit_pbr(idx2, shade_n, in.world, c, surf.albedo, mat2);
                let v2 = res2.diffuse + res2.spec * spec_extra;
                let rgb2 = select(clamp(v2, vec3f(0.0), vec3f(255.0)), max(v2, vec3f(0.0)), hdr);
                color2 = vec4f(rgb2 / 255.0, in.color2.a);
            } else {
                let v2 = lit_rgb_occ(idx2, shade_n, in.world, c, spec_extra);
                let rgb2 = select(clamp(v2, vec3f(0.0), vec3f(255.0)), max(v2, vec3f(0.0)), hdr);
                color2 = vec4f(rgb2 / 255.0, in.color2.a);
            }
        }
    }
    let v = VertexOut(in.position, surf.uv, vec4f(rgb / 255.0, in.color.a), in.fog, in.uv2, color2, in.fog2, in.q);
    var stage = prepare_layered_texel(v, surf.texel);
    if (pbr && any(pbr_spec > vec3f(0.0))) {
        var spec = pbr_spec;
        if (draw_fog_on()) {
            spec = spec * clamp(in.fog, 0.0, 1.0);
        }
        if ((draw.light.y & 8u) == 0u) {
            spec = premultiplied(spec, stage.alpha, fw & 3u, draw_fix(), whole, hdr);
        }
        let combined = stage.rgb + spec;
        stage.rgb = select(min(combined, vec3f(255.0)), max(combined, vec3f(0.0)), hdr && !whole);
    }
    let shades = lit_shades_geom(in, plane, surf.geo_n, shade_n);
    return finish_shaded(v, stage, shades.shade * occ, shades.shade2 * occ);
}

fn lit_color_surf(in: VertexOutputs, surf: LitSurface, plane: vec3f) -> vec4f {
    return lit_color_surf_occ(in, surf, plane, vec3f(1.0));
}

// The finished color of a pixel with a lighting record: derivatives run at top in uniform control
// flow before any discard; companion UV/depth derivatives are guarded by uniform draw flags.
fn lit_color(in: VertexOutputs) -> vec4f {
    let dpdx_w = dpdx(in.world);
    let dpdy_w = dpdy(in.world);
    var duv_dx = vec2f(0.0);
    var duv_dy = vec2f(0.0);
    var dz_dx = 0.0;
    var dz_dy = 0.0;
    if ((draw_flags_w() & (DRAW_FLAG_HAS_PBR_RMH | DRAW_FLAG_HAS_NORMAL_MAP)) != 0u && draw_textured() != 0u) {
        duv_dx = dpdx(in.uv);
        duv_dy = dpdy(in.uv);
        if ((draw_flags_w() & DRAW_FLAG_HAS_PBR_RMH) != 0u) {
            let z_inv = 1.0 / max(in.position.w, 1e-6);
            dz_dx = dpdx(z_inv);
            dz_dy = dpdy(z_inv);
        }
    }
    let plane = cross(dpdy_w, dpdx_w);
    let surf = lit_prepare_surface(in, dpdx_w, dpdy_w, duv_dx, duv_dy, dz_dx, dz_dy, plane);
    return lit_color_surf(in, surf, plane);
}

// The color before light of a pixel lit here (the base color output): c times M. A record of the
// shade program colors nothing: its vertices' color before light is already c times M.
fn lit_base(in: VertexOutputs) -> vec3f {
    if (lighting[draw.light.x].modes.x == LIGHT_PROGRAM_SHADE) {
        return in.base.rgb * 255.0;
    }
    return in.base.rgb * 255.0 * lighting[draw.light.x].material.rgb;
}

@fragment
fn fs_lit(in: VertexOutputs) -> @location(0) vec4f {
    return lit_color(in);
}
