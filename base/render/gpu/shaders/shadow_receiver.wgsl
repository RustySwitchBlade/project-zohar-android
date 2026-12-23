// Depth-peel pass for the first opaque static-map receiver surface behind dynamic shadow casters
// (zr_gpu_shadow_receiver_draw). Shares the vertex input and group 0/1 layouts of shadow.wgsl, and
// reads the dilated tile min-caster depth + per-texel caster depth in group 2 to discard ceilings
// and map surfaces closer to the light than the casters.

struct Record {
    item: u32,
    cascade: u32,
    alpha_test: u32,
    alpha_ref: u32,
    window: vec4f, // u scale, u offset, v scale, v offset
    scroll: vec4f,
}

struct Item {
    matrix: mat4x4f,
    bones: vec4u, // first matrix, count, joints per vertex, flags
    owner: u32,
    unused_0: u32,
    unused_1: u32,
    unused_2: u32,
}

@group(0) @binding(0) var<storage, read> records: array<Record>;
@group(0) @binding(1) var<storage, read> items: array<Item>;
@group(0) @binding(2) var<storage, read> bones: array<mat4x4f>;
@group(0) @binding(3) var<storage, read> cascades: array<mat4x4f>;
@group(1) @binding(0) var tex: texture_2d<f32>;
@group(1) @binding(1) var samp: sampler;
@group(2) @binding(0) var receiver_tiles: texture_2d_array<f32>;
@group(2) @binding(1) var caster_depth: texture_depth_2d_array;

const SHADOW_MIRROR_Y: u32 = 1u;

struct VertexIn {
    @location(0) position: vec3f,
    @location(1) st: vec2f,
    @location(2) joints: vec4u,
    @location(3) weights: vec4f,
}

struct VertexOut {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) @interpolate(flat) record: u32,
    @location(2) @interpolate(flat) clip_tol: f32,
}

fn row_point(m: mat4x4f, p: vec3f) -> vec3f {
    return ((m[0].xyz * p.x + m[1].xyz * p.y) + m[2].xyz * p.z) + m[3].xyz;
}

@vertex
fn vs_shadow_receiver(in: VertexIn, @builtin(instance_index) index: u32) -> VertexOut {
    let record = records[index];
    let item = items[record.item];
    var p = in.position;
    let mode = item.bones.z;
    if (item.bones.y > 0u && mode != 0u) {
        var sum = vec3f(0.0);
        let limit = select(select(4u, 2u, mode == 2u), 1u, mode == 1u);
        for (var k = 0u; k < limit; k = k + 1u) {
            let joint = in.joints[k];
            if (joint == 255u) {
                if (mode == 4u) {
                    break;
                }
                continue;
            }
            if (joint >= item.bones.y) {
                continue;
            }
            let weight = select(in.weights[k], 1.0, mode == 1u);
            sum = sum + weight * row_point(bones[item.bones.x + joint], p);
        }
        p = sum;
        if ((item.bones.w & SHADOW_MIRROR_Y) != 0u) {
            p.y = -p.y;
        }
    }
    let world = row_point(item.matrix, p);
    let m = cascades[record.cascade];
    var out: VertexOut;
    out.position = m * vec4f(world, 1.0);
    out.uv = vec2f((in.st.x + record.scroll.x) * record.window.x + record.window.y,
                   (in.st.y + record.scroll.y) * record.window.z + record.window.w);
    out.record = index;
    out.clip_tol = 0.08 * length(vec3f(m[0].z, m[1].z, m[2].z));
    return out;
}

fn receiver_peel_discard(pos: vec4f, cascade: u32, tile_shift: u32, clip_tol: f32) -> bool {
    let px = vec2i(pos.xy);
    let layer = i32(cascade);
    let tile_min = textureLoad(receiver_tiles, px >> vec2u(tile_shift), layer, 0).x;
    if (tile_min >= 1.0) {
        return true;
    }
    // caster_depth holds the farthest dynamic caster depth at this texel (0.0 where empty).
    // Only discard static-map surfaces when the caster extends meaningfully past them (> 8 cm in
    // world space along the light ray): limbs standing in front of furniture (cf0070) easily exceed
    // 8 cm and keep their full floor shadow, whereas seated hands/clothes clipping a few cm into a
    // thin bench seat (ev3300) do not punch holes through the bench into the floor underneath.
    let texel_caster_max = textureLoad(caster_depth, px, layer, 0);
    if (texel_caster_max <= 0.0) {
        return true;
    }
    return pos.z <= texel_caster_max - clip_tol;
}

fn shadow_alpha_passes(mode: u32, alpha: f32, reference: f32) -> bool {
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

@fragment
fn fs_shadow_receiver(in: VertexOut) {
    let record = records[in.record];
    if (receiver_peel_discard(in.position, record.cascade, 3u, in.clip_tol)) {
        discard;
    }
}

@fragment
fn fs_shadow_receiver_16(in: VertexOut) {
    let record = records[in.record];
    if (receiver_peel_discard(in.position, record.cascade, 4u, in.clip_tol)) {
        discard;
    }
}

@fragment
fn fs_shadow_receiver_alpha(in: VertexOut) {
    let record = records[in.record];
    let scale = select(255.0, 128.0, (record.alpha_test & 256u) != 0u);
    let alpha = floor(textureSample(tex, samp, in.uv).a * scale + 0.5);
    if (!shadow_alpha_passes(record.alpha_test & 255u, alpha, f32(record.alpha_ref)) ||
        receiver_peel_discard(in.position, record.cascade, 3u, in.clip_tol)) {
        discard;
    }
}

@fragment
fn fs_shadow_receiver_alpha_16(in: VertexOut) {
    let record = records[in.record];
    let scale = select(255.0, 128.0, (record.alpha_test & 256u) != 0u);
    let alpha = floor(textureSample(tex, samp, in.uv).a * scale + 0.5);
    if (!shadow_alpha_passes(record.alpha_test & 255u, alpha, f32(record.alpha_ref)) ||
        receiver_peel_discard(in.position, record.cascade, 4u, in.clip_tol)) {
        discard;
    }
}
