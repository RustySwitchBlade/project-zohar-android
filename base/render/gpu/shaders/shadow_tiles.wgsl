// What lies around each tile of a shadow map's layers (zr_gpu_shadow_tiles), in two compute
// dispatches inside one compute pass. cs_tiles keeps, for each tile of tile x tile texels in layer
// gid.z, the nearest and farthest depth, the min and max caster ground heights (for floor-fade
// early-outs even when multiple casters share a tile), and the owner of its casters: the one object
// that every texel with a caster belongs to, 0 when no texel has one, and SHADOW_MIXED when they
// belong to several objects or to none. cs_spread keeps the same of each tile and its eight
// neighbours.

const SHADOW_MIXED: u32 = 0xFFFFFFFFu;
const SHADOW_FLOORS: u32 = 256u;

struct ShadowReceive {
    matrix: array<mat4x4f, 4>,
    texel: array<vec4f, 4>,
    direction: vec4f,
    view: vec4f,
    fade: vec4f,
    params: vec4f,
    floors: array<vec4f, 64>,
}

// Pass 0 (cs_tiles) bindings
@group(0) @binding(0) var depth_array: texture_depth_2d_array;
@group(0) @binding(1) var owner_array: texture_2d_array<u32>;
@group(0) @binding(2) var nearest_sampler: sampler;
@group(0) @binding(3) var<storage, read> touched: array<u32>;
@group(0) @binding(4) var<uniform> shadow: ShadowReceive;
@group(0) @binding(5) var out_tiles: texture_storage_2d_array<rgba32float, write>;
@group(0) @binding(6) var out_tile_owners: texture_storage_2d_array<r32uint, write>;

// Pass 1 (cs_spread) bindings
@group(0) @binding(7) var in_tiles: texture_2d_array<f32>;
@group(0) @binding(8) var in_tile_owners: texture_2d_array<u32>;
@group(0) @binding(9) var out_spread: texture_storage_2d_array<rgba32float, write>;
@group(0) @binding(10) var out_spread_owners: texture_storage_2d_array<r32uint, write>;

// The owner of two sets of casters.
fn owner_join(a: u32, b: u32) -> u32 {
    if (a == 0u || a == b) {
        return b;
    }
    if (b == 0u) {
        return a;
    }
    return SHADOW_MIXED;
}

// One thread per tile (8x8 threads = 64 tiles per workgroup): empty tiles exit immediately,
// and touched tiles cache the last caster owner to skip redundant uniform ground-height loads.
@compute @workgroup_size(8, 8, 1)
fn cs_tiles(@builtin(global_invocation_id) gid: vec3u) {
    let tiles_dim = textureDimensions(out_tiles);
    if (gid.x >= tiles_dim.x || gid.y >= tiles_dim.y) {
        return;
    }
    let layer = gid.z;
    // The words of each layer start a whole number of 64 words (256 bytes) apart, as
    // shadow_map_make places them (touched_stride). Not arrayLength over textureNumLayers: wgpu 29
    // translates textureNumLayers for Direct3D 12 into the count of mip levels (gfx-rs/wgpu#9542,
    // fixed from wgpu 30 on), 1 here, so every layer after the first read past its words, found
    // no tile touched and lost its shadows.
    let stride_words = (tiles_dim.x * tiles_dim.y + 63u) / 64u * 64u;
    if (touched[layer * stride_words + gid.y * tiles_dim.x + gid.x] == 0u) {
        textureStore(out_tiles, vec2i(gid.xy), layer, vec4f(1.0, 1.0, 1e30, -1e30));
        textureStore(out_tile_owners, vec2i(gid.xy), layer, vec4u(0u, 0u, 0u, 0u));
        return;
    }
    let side = textureDimensions(depth_array).x;
    let tile = side / max(tiles_dim.x, 1u);
    let origin = vec2f(gid.xy * tile);
    let inv_side = 1.0 / f32(side);
    var nearest = 1.0;
    var farthest = 0.0;
    var min_ground = 1e30;
    var max_ground = -1e30;
    var owner = 0u;
    var last_w = 0xFFFFFFFFu;
    for (var y = 0u; y < tile; y = y + 2u) {
        for (var x = 0u; x < tile; x = x + 2u) {
            let point = (origin + vec2f(f32(x) + 1.0, f32(y) + 1.0)) * inv_side;
            let depths = textureGather(depth_array, nearest_sampler, point, layer);
            nearest = min(nearest, min(min(depths.x, depths.y), min(depths.z, depths.w)));
            farthest = max(farthest, max(max(depths.x, depths.y), max(depths.z, depths.w)));
            if (any(depths < vec4f(1.0))) {
                let words = textureGather(0, owner_array, nearest_sampler, point, layer);
                for (var c = 0; c < 4; c = c + 1) {
                    if (depths[c] < 1.0) {
                        let w = words[c];
                        if (w != last_w) {
                            last_w = w;
                            owner = owner_join(owner, select(SHADOW_MIXED, w, w != 0u));
                            if (w >= 1u && w <= SHADOW_FLOORS) {
                                let g = shadow.floors[(w - 1u) >> 2u][(w - 1u) & 3u];
                                min_ground = min(min_ground, g);
                                max_ground = max(max_ground, g);
                            } else {
                                // An ownerless caster always keeps 1.0 regardless of receiver height.
                                min_ground = -1e30;
                            }
                        }
                    }
                }
            }
        }
    }
    textureStore(out_tiles, vec2i(gid.xy), layer, vec4f(nearest, farthest, min_ground, max_ground));
    textureStore(out_tile_owners, vec2i(gid.xy), layer, vec4u(owner, 0u, 0u, 0u));
}

var<workgroup> sp_vals: array<vec4f, 100>;
var<workgroup> sp_owner: array<u32, 100>;

@compute @workgroup_size(8, 8, 1)
fn cs_spread(@builtin(workgroup_id) wid: vec3u,
             @builtin(local_invocation_id) lid: vec3u,
             @builtin(local_invocation_index) lidx: u32) {
    let dim = vec2i(textureDimensions(in_tiles));
    let last = dim - vec2i(1);
    let layer = wid.z;
    let base = vec2i(wid.xy * 8u) - vec2i(1);
    for (var i = lidx; i < 100u; i = i + 64u) {
        let sx = i32(i % 10u);
        let sy = i32(i / 10u);
        let t = clamp(base + vec2i(sx, sy), vec2i(0), last);
        sp_vals[i] = textureLoad(in_tiles, t, layer, 0);
        sp_owner[i] = textureLoad(in_tile_owners, t, layer, 0).r;
    }
    workgroupBarrier();
    let centre = vec2i(wid.xy * 8u + lid.xy);
    if (centre.x >= dim.x || centre.y >= dim.y) {
        return;
    }
    var vals = vec4f(1.0, 0.0, 1e30, -1e30);
    var owner = 0u;
    for (var dy = 0u; dy < 3u; dy = dy + 1u) {
        let row = (lid.y + dy) * 10u + lid.x;
        for (var dx = 0u; dx < 3u; dx = dx + 1u) {
            let idx = row + dx;
            let around = sp_vals[idx];
            vals = vec4f(min(vals.x, around.x), max(vals.y, around.y),
                         min(vals.z, around.z), max(vals.w, around.w));
            owner = owner_join(owner, sp_owner[idx]);
        }
    }
    textureStore(out_spread, centre, layer, vals);
    textureStore(out_spread_owners, centre, layer, vec4u(owner, 0u, 0u, 0u));
}
