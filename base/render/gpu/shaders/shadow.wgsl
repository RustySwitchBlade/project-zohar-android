// The depth passes of the shadow maps (zr_gpu_shadow_draw): a caster's vertices through its joints
// and its matrix to the world, then through its cascade's matrix to the map. Matrices are rows
// first with points as row vectors, as the scene's data has them: read as WGSL matrices their
// columns are those rows, so m * p is p times the matrix.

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
    owner: u32, // the object the caster belongs to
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
// The tiles of the layer drawn (SHADOW_TILE x SHADOW_TILE texels, shadow_tiles.wgsl), one word each,
// row by row: a pixel of a caster sets its tile's word, so that the tiles' pass reads only the tiles
// that may hold a caster. The words are cleared before the layer's pass.
@group(2) @binding(0) var<storage, read_write> touched: array<u32>;

// Marks the tile of a pixel of a caster. Power-of-two tile side avoids sqrt and int divide.
fn touch(position: vec4f, tile_shift: u32) {
    let side = 1u << (firstTrailingBit(arrayLength(&touched)) >> 1u);
    let tile = vec2u(position.xy) >> vec2u(tile_shift);
    touched[tile.y * side + tile.x] = 1u;
}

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
    // The texel's word of the owner texture: the caster's object.
    @location(2) @interpolate(flat) owner: u32,
}

// p through the first three lanes of a matrix's rows, the last row added.
fn row_point(m: mat4x4f, p: vec3f) -> vec3f {
    return ((m[0].xyz * p.x + m[1].xyz * p.y) + m[2].xyz * p.z) + m[3].xyz;
}

@vertex
fn vs_shadow(in: VertexIn, @builtin(instance_index) index: u32) -> VertexOut {
    let record = records[index];
    let item = items[record.item];
    var p = in.position;
    let mode = item.bones.z;
    if (item.bones.y > 0u && mode != 0u) {
        // The joints of the skinned programs: the programs for one joint take the first with a weight
        // of 1, those for two read both entries, those for up to four stop at the first unused one.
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
    var out: VertexOut;
    out.position = cascades[record.cascade] * vec4f(world, 1.0);
    out.uv = vec2f((in.st.x + record.scroll.x) * record.window.x + record.window.y,
                   (in.st.y + record.scroll.y) * record.window.z + record.window.w);
    out.record = index;
    out.owner = item.owner;
    return out;
}

// An opaque caster: its object's number into the owner texture beside its depth.
@fragment
fn fs_shadow(in: VertexOut) -> @location(0) u32 {
    touch(in.position, 3u);
    return in.owner;
}

@fragment
fn fs_shadow_16(in: VertexOut) -> @location(0) u32 {
    touch(in.position, 4u);
    return in.owner;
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

// A caster cut by its texture's alpha: the texel's alpha byte against the test of its pass.
@fragment
fn fs_shadow_alpha(in: VertexOut) -> @location(0) u32 {
    let record = records[in.record];
    let scale = select(255.0, 128.0, (record.alpha_test & 256u) != 0u);
    let alpha = floor(textureSample(tex, samp, in.uv).a * scale + 0.5);
    if (!shadow_alpha_passes(record.alpha_test & 255u, alpha, f32(record.alpha_ref))) {
        discard;
    }
    touch(in.position, 3u);
    return in.owner;
}

@fragment
fn fs_shadow_alpha_16(in: VertexOut) -> @location(0) u32 {
    let record = records[in.record];
    let scale = select(255.0, 128.0, (record.alpha_test & 256u) != 0u);
    let alpha = floor(textureSample(tex, samp, in.uv).a * scale + 0.5);
    if (!shadow_alpha_passes(record.alpha_test & 255u, alpha, f32(record.alpha_ref))) {
        discard;
    }
    touch(in.position, 4u);
    return in.owner;
}

// Depth-only alpha-tested fragment stage for the farthest-caster (GREATER) pass.
@fragment
fn fs_shadow_max_alpha(in: VertexOut) {
    let record = records[in.record];
    let scale = select(255.0, 128.0, (record.alpha_test & 256u) != 0u);
    let alpha = floor(textureSample(tex, samp, in.uv).a * scale + 0.5);
    if (!shadow_alpha_passes(record.alpha_test & 255u, alpha, f32(record.alpha_ref))) {
        discard;
    }
}
