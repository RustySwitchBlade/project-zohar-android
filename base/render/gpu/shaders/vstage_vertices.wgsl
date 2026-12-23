// The vertex stage of the scene renderer on the graphics card: the vertex pass.
//
// One invocation per vertex of every run that the frame gives to the card, the runs one after
// another. The strips of map blocks are short (a few vertices), so a workgroup spans several
// runs: the group table names the run that holds the group's first vertex, and each invocation
// walks from there to its own run. The runs of one item share their program, so the branches
// on it are mostly the same within a group.
//
// The pass follows base/render/services/zr_scene.cpp step by step: stage_shape_blend (colors,
// or positions with s and normals with t), stage_skin with the mirror, the copy of the normals
// that the point lights of the rigid ADD highlight programs see, stage_normalize,
// stage_positions (the clip product and test, the divide, the screen position in sixteenths,
// the depth, s and t from the UV scroll and the window or from the projector, q, the fog byte),
// and stage_colors with vertex_program for every family: vertex color, light, highlight, two
// strips and reflection, the point lights with their normal from the vertex or from the normal
// table, the front face programs and the other programs of the rigid ADD family, the program of
// six lights and the split ambient with the light record of each run's material, the hard step
// of the projected texture, the flat colors of the drop shadow and of the silhouette, and the
// silhouette's alpha limit. Each x_ call is one operation of the C++ code, in its order. The x_
// functions come from one of two sets placed before this text: vstage_integer.wgsl (the
// processor's operations in integer arithmetic, bit for bit) or vstage_native.wgsl (the card's
// own floats). Every value is held as its 32-bit pattern, three of them in a vec3<u32>.
//
// The integer operations are long, and the HLSL compilers of Direct3D 12 copy every call into the
// place it is made. So a formula the stage repeats (the same product on each lane, or a product
// that several programs share) is written once, in a loop over its lanes or ahead of the branches
// that use it. A value computed for a program that does not use it is thrown away.
//
// A vertex outside the clip volume gets an output of zeros, as the processor's stage leaves it,
// so of such a vertex only the position after the shape blend and the joints is computed (the
// face test needs it): its normal, color, texture coordinates and light terms are not. The
// processor computes them and does not use them, so the outputs are the same.
//
// Output per vertex: the device vertex of zr_frame.cpp's convert (x / 16, y / 16, z, q, u, v,
// the color bytes, fog / 255), the vertex of its second strip where the run has one, the
// position after the shape blend and the joints for the face test of the triangle pass, a flag
// word for the triangle pass: bit 0 outside the clip volume, bit 2 the vertex ends a triangle, bit 3
// kept beyond the original's clip volume (stage_positions's beyond), bits 4..6 widescreen side-guard
// flags (horiz_only, x_neg, x_pos), bits 7..11 trivial frustum rejection outcodes (behind, left,
// right, bottom, top), the run's index from bit 12 on, and what the extra outputs know of the vertex (ZrGpuSurface, with the
// second strip's vertex too): its position in the frame before (x, y and q, q 0 for none) for the
// motion output, its position in the world and its normal there.
//
// The position in the frame before follows stage_previous of zr_scene.cpp: the item's record of
// the frame before gives the clip product and the screen of that frame, and unless the positions
// before the clip product are this frame's, its joint matrices, its shape weight and its mirror.
// It is computed in the card's own floats in both variants: it never reaches the picture. An
// item without a record has no motion.
//
// The position in the world and the normal there follow stage_surface of zr_scene.cpp, in the
// card's own floats too: the position after the shape blend, the joints and the mirror through
// the item's world matrix, the normal after the same (its y turned over with the mirror) through
// the item's matrix of normals and brought to length 1, or the direction of the normal table
// for a block with normal indices and no normals.

@group(0) @binding(0) var<storage, read> P: array<u32>;
@group(0) @binding(1) var<storage, read> A: array<u32>;
@group(0) @binding(2) var<storage, read_write> V: array<u32>;
@group(0) @binding(3) var<storage, read_write> F: array<u32>;
@group(0) @binding(4) var<storage, read_write> W: array<u32>;
@group(0) @binding(5) var<storage, read_write> M: array<u32>;

// The header of P: where each table starts, in words, and the counts (zr_vstage.h).
const H_ITEMS: u32 = 1u;
const H_RUNS: u32 = 2u;
const H_GROUPS: u32 = 3u;
const H_VERTICES: u32 = 5u;
const H_FOG: u32 = 6u;
const H_RUN_COUNT: u32 = 7u;
const H_ITEM_EXTRAS: u32 = 8u;
const H_LIGHTS: u32 = 9u;
const H_BONES: u32 = 10u;
const H_MATERIALS: u32 = 12u;
const H_BONE_LISTS: u32 = 13u;
const H_NORMAL_TABLE: u32 = 14u;
const H_VIEWS: u32 = 0u;
const H_FLAGS: u32 = 15u; // bit 0: unsnapped positions; bit 1: count triangles; bit 2: motion vectors
const H_FLAG_MOTION: u32 = 4u;
const H_PREVIOUS: u32 = 16u;
const H_PREVIOUS_RECORDS: u32 = 17u;
const H_JITTER: u32 = 18u; // x and y: the offset of the vertices in units of the drawing space

// A view: screen scale x, y, z, screen offset x, y, z, the draw origin in sixteenths.
const VIEW_WORDS: u32 = 12u;
// An item.
const ITEM_WORDS: u32 = 56u;
const I_CLIP: u32 = 0u;
const I_VIEW: u32 = 16u;
const I_FLAGS: u32 = 17u;
const I_FOG: u32 = 20u;
const I_MULTIPLY: u32 = 24u;
const I_LIGHT: u32 = 28u;
const I_EXTRA: u32 = 29u;
const I_FOG_BYTE: u32 = 30u;
const I_FLAT_COLOR: u32 = 31u;
const I_WORLD: u32 = 32u;         // rows 0 to 3 of the world matrix, 3 words each
const I_NORMAL_MATRIX: u32 = 44u; // 3 rows of 3
const I_KEY: u32 = 53u;           // the item's key, low word first
// The bits of an item's flags.
const FLAG_LIT: u32 = 1u;
const FLAG_NO_FOG: u32 = 2u;
const FLAG_FOG_CONSTANT: u32 = 16u;
const FLAG_POINT_LIGHTS: u32 = 32u;
const FLAG_ADD_SKINNED: u32 = 64u;
const FLAG_NORMALIZE: u32 = 128u;
const FLAG_SKINNED: u32 = 1024u;
const FLAG_MIRROR: u32 = 2048u;
const FLAG_LANES3: u32 = 16384u;
const FLAG_ADD_RIGID: u32 = 32768u;
const FLAG_FRONT_PROGRAMS: u32 = 0x80000u;
const FLAG_RAW_POINT_NORMALS: u32 = 0x100000u;
const FLAG_FLAT: u32 = 0x200000u;
const FLAG_NO_CLIP_TEST: u32 = 0x400000u;
const FLAG_ALPHA110: u32 = 0x800000u;
const FLAG_HARD_STEP: u32 = 0x1000000u;
const FLAG_PROJECTOR: u32 = 0x2000000u;
const FLAG_PIXEL_LIGHT: u32 = 0x4000000u;
const FLAG_ALPHA_FADE: u32 = 0x8000000u;
const FLAG_PLANE_DROP: u32 = 0x10000000u;
const FLAG_FACING_DROP: u32 = 0x20000000u;
const FLAG_SCREEN_SAMPLE: u32 = 0x40000000u;
// The color programs.
const PROGRAM_LIGHT: u32 = 0u;
const PROGRAM_HIGHLIGHT: u32 = 1u;
const PROGRAM_TWO_STRIPS: u32 = 2u;
const PROGRAM_REFLECTION: u32 = 3u;
// The routines of the six-light program by material (kMatSixProgram 1 to 3).
const PROGRAM_SIX_HIGHLIGHT: u32 = 4u;
const PROGRAM_SIX_STRIP: u32 = 5u;
const PROGRAM_SIX_ENVIRONMENT: u32 = 6u;
// The emboss routine of both programs (kMatSixProgram 6).
const PROGRAM_SIX_EMBOSS: u32 = 7u;
const SIX_EMBOSS: u32 = 6u;
// An item's extension.
const IX_WORDS: u32 = 72u;
const X_BONES: u32 = 0u;
const X_BONE_COUNT: u32 = 1u;
const X_SHAPE_SHIFT: u32 = 3u;
const X_SHAPE_FRACTION: u32 = 4u;
const X_SHAPE_REST: u32 = 5u;
const X_ROTATION: u32 = 6u;
const X_REFLECTION_WINDOW: u32 = 8u;
const X_REFLECTION_ROTATION: u32 = 12u;
const X_PROJECTOR: u32 = 24u;
const X_PROJECTION_WINDOW: u32 = 40u;
const X_FADE: u32 = 48u; // the plane, the start, the length and 1 / length (ZrDrawItem.alpha_fade)
const X_PLANES: u32 = 56u; // the two planes of ZrDrawItem.plane_drop
const X_FACING: u32 = 64u; // the direction and the centre of ZrDrawItem.facing_drop
// A light record.
const LIGHT_WORDS: u32 = 92u;
const L_DIRECTION: u32 = 0u;
const L_COLOR: u32 = 12u;
const L_AMBIENT: u32 = 24u;
const L_CAMERA: u32 = 28u;
const L_POINT_POSITION: u32 = 32u;
const L_POINT_COLOR: u32 = 44u;
const L_POINT_COUNT: u32 = 56u;
const L_PROGRAM: u32 = 57u; // 1: six lights and the split ambient, 2: the field program
const L_FLAGS: u32 = 58u; // ZrLightParams.flags
const L_DIRECTION_MORE: u32 = 60u;
const L_COLOR_MORE: u32 = 72u;
const L_AMBIENT_LOWER: u32 = 84u;
const L_SPLIT_AXIS: u32 = 88u;
const LIGHT_PROGRAM_SIX_SPLIT: u32 = 1u;
const LIGHT_PROGRAM_FIELD: u32 = 2u;
// ZrLightParams.flags: ZR_LIGHT_FIX_FADE_PLANE and ZR_LIGHT_POINTS_BY_DISTANCE.
const LIGHT_FIX_FADE_PLANE: u32 = 1u;
const LIGHT_POINTS_BY_DISTANCE: u32 = 2u;
// A material record.
const MAT_WORDS: u32 = 42u;
const M_COLOR: u32 = 0u;
const M_MAP: u32 = 4u; // u scale, u offset, v scale, v offset
const M_SPECULAR: u32 = 8u;
const M_SQUARINGS: u32 = 11u;
const M_SPECULAR_COLOR: u32 = 12u;
const M_REFLECTION_MAP: u32 = 15u;
const M_REFLECTION_COLOR: u32 = 19u;
const M_LIGHT: u32 = 20u; // the run's own light record, or NONE for the item's
const M_DEPTH_OFFSET: u32 = 21u; // added to the offset of the screen depth (the map program's move)
const M_MULTIPLY: u32 = 24u; // the run's multiply color
const M_SIX_PROGRAM: u32 = 28u; // the routine of the six-light program, 0 for the item's program
const M_FADE_SPECULAR: u32 = 29u; // 1: the strip highlight takes the vertex's fade factor
const M_SECOND_SCROLL: u32 = 30u;
const M_SECOND_SCALE: u32 = 32u;
const M_SCROLL: u32 = 34u; // the scroll of the run's first layer
const M_DISTANCE_FADE: u32 = 36u; // start and range of the fade by the distance from the camera, range 0 for none
const M_POINT: u32 = 38u; // the point of the vertex colour program's point highlight
const M_EMBOSS: u32 = 41u; // the scale of light 0's direction in the emboss routine's shift
// A block record, in the arena.
const B_POSITIONS: u32 = 0u;
const B_TEX_T: u32 = 1u;
const B_NORMALS: u32 = 2u;
const B_COLORS: u32 = 3u;
const B_COLOR_KIND: u32 = 4u; // 0 none, 1 floats, 2 bytes, 3 signed bytes
const B_JOINT_INDICES: u32 = 6u;
const B_JOINT_WEIGHTS: u32 = 7u;
const B_MORPH: u32 = 8u;
const B_MORPH_QUADWORDS: u32 = 9u;
const B_NORMAL_INDICES: u32 = 10u; // a byte address
const B_EMBOSS: u32 = 11u; // the emboss vectors, 9 words per vertex
// A run.
const RUN_WORDS: u32 = 8u;
const R_ITEM: u32 = 0u;
const R_COUNT: u32 = 1u;
const R_FIRST: u32 = 2u;
const R_BLOCK: u32 = 3u;
const R_LOCAL: u32 = 4u;
const R_MATERIAL: u32 = 5u;
const R_MODES: u32 = 6u; // bits 2 and 3: 1 the highlight strip, 2 the reflection strip, 3 a six-light routine's
const R_SECOND: u32 = 7u;

// An item's record of the frame before.
const PREVIOUS_WORDS: u32 = 28u;
const PV_CLIP: u32 = 0u;
const PV_SCALE: u32 = 16u;
const PV_OFFSET: u32 = 18u;
const PV_ORIGIN: u32 = 20u;
const PV_BONES: u32 = 22u;
const PV_BONE_COUNT: u32 = 23u;
const PV_SHAPE_SHIFT: u32 = 24u;
const PV_SHAPE_FRACTION: u32 = 25u;
const PV_SHAPE_REST: u32 = 26u;
const PV_FLAGS: u32 = 27u;
const PV_FLAG_POSE: u32 = 1u;
const PV_FLAG_MIRROR: u32 = 2u;
const PV_FLAG_BLEND: u32 = 4u;

const NONE: u32 = 0xffffffffu;
const ZERO: u32 = 0u;
const ONE: u32 = 0x3f800000u;
const HALF: u32 = 0x3f000000u;
const F110: u32 = 0x42dc0000u;
const F128: u32 = 0x43000000u;
// stage_positions's kClipGuard (4096) and direct_clip w ≈ 0 bounds.
const CLIP_GUARD: u32 = 0x45800000u;
const DIRECT_CLIP_W: u32 = 0x3c000000u;     // 1 / 128 = 0.0078125
const DIRECT_CLIP_BOUND: u32 = 0x46800000u; // 16384.0
const FOUR: u32 = 0x40800000u;
const NEG_FOUR: u32 = 0xc0800000u;
const F255: u32 = 0x437f0000u;
const F16777215: u32 = 0x4b7fffffu;
// The largest float, which the console's division by 0 gives.
const LARGEST: u32 = 0x7f7fffffu;
const NORMAL_TABLE_SIZE: u32 = 114u;
// A ZrGpuSurface: the motion, the position in the world, the normal as four 16-bit fractions, the
// color before light as four bytes, the identity.
const SURFACE_WORDS: u32 = 11u;
const NORMAL_NONE: i32 = 0;
const NORMAL_TABLE: i32 = 16384;
const NORMAL_VERTEX: i32 = 32767;

fn load3(at: u32) -> vec3<u32> {
    return vec3<u32>(P[at], P[at + 1u], P[at + 2u]);
}

fn arena3(at: u32) -> vec3<u32> {
    return vec3<u32>(A[at], A[at + 1u], A[at + 2u]);
}

// dot3 of zr_scene.cpp: (a0 b0 + a1 b1) + a2 b2. The sums of products here are loops whose first
// product starts the sum: compilers that copy each operation into every place it is called (the
// HLSL ones of Direct3D 12 do) then keep one product and one sum, not three of each.
fn dot3(a: vec3<u32>, b: vec3<u32>) -> u32 {
    var acc = ZERO;
    for (var k = 0u; k < 3u; k = k + 1u) {
        let prod = x_mul(a[k], b[k]);
        if (k == 0u) {
            acc = prod;
        } else {
            acc = x_add(acc, prod);
        }
    }
    return acc;
}

fn sub3(a: vec3<u32>, b: vec3<u32>) -> vec3<u32> {
    return vec3<u32>(x_sub(a.x, b.x), x_sub(a.y, b.y), x_sub(a.z, b.z));
}

// (w0 E0 + w1 E1) + w2 E2 for lane k of three colors of four words from at on.
fn weighted(w: vec3<u32>, at: u32, k: u32) -> u32 {
    var acc = ZERO;
    for (var i = 0u; i < 3u; i = i + 1u) {
        let prod = x_mul(w[i], P[at + 4u * i + k]);
        if (i == 0u) {
            acc = prod;
        } else {
            acc = x_add(acc, prod);
        }
    }
    return acc;
}

// value > 0 ? value : 0.
fn positive(value: u32) -> u32 {
    return select(ZERO, value, x_gt(value, ZERO));
}

// ((m0 p0 + m4 p1) + m8 p2) + m12 of a matrix of P at m, for lane j.
fn row(m: u32, j: u32, x: u32, y: u32, z: u32) -> u32 {
    let v = vec3<u32>(x, y, z);
    var acc = ZERO;
    for (var i = 0u; i < 4u; i = i + 1u) {
        var prod: u32;
        if (i < 3u) {
            prod = x_mul(P[m + 4u * i + j], v[i]);
        } else {
            prod = P[m + 12u + j];
        }
        if (i == 0u) {
            acc = prod;
        } else {
            acc = x_add(acc, prod);
        }
    }
    return acc;
}

// What the shape blend of a run reads: its targets in the arena, how many quadwords they are,
// the whole part of the weight as a shift, the fraction and 1 - fraction.
struct Shape {
    base: u32,
    quadwords: i32,
    shift: i32,
    f: u32,
    rest: u32,
}

// stage_shape_blend for value j of a run: a (1 - f) + b f in the first lanes, where a and b are
// the quadwords 2 j + shift and the next one of the run's targets, 0 outside them. The other
// lanes keep what the value had.
fn shape_blend(v: vec4<u32>, j: u32, lanes: u32, s: Shape) -> vec4<u32> {
    let first = i32(2u * j) + s.shift;
    var out = v;
    for (var k = 0u; k < lanes; k = k + 1u) {
        var a = ZERO;
        var b = ZERO;
        if (first >= 0 && first < s.quadwords) {
            a = A[s.base + u32(first) * 4u + k];
        }
        if (first + 1 >= 0 && first + 1 < s.quadwords) {
            b = A[s.base + u32(first + 1) * 4u + k];
        }
        out[k] = x_add(x_mul(a, s.rest), x_mul(b, s.f));
    }
    return out;
}

// What stage_skin reads for one vertex: the four joint indices, where its weights are, the
// item's joint list and its length, the joint mode.
struct Skin {
    indices: u32,
    weights: u32,
    list: u32,
    count: u32,
    mode: u32,
}

// The weighted sum of stage_skin over the vertex's joints for one value: the position (with
// the translation) or the normal (without).
fn skin(s: Skin, value: vec3<u32>, translate: bool) -> vec3<u32> {
    let limit = select(select(4u, 2u, s.mode == 2u), 1u, s.mode == 1u);
    var sum = vec3<u32>(ZERO, ZERO, ZERO);
    for (var k = 0u; k < limit; k = k + 1u) {
        let index = (s.indices >> (k * 8u)) & 0xffu;
        if (index == 0xffu) {
            if (s.mode == 4u) {
                break;
            }
            continue;
        }
        if (index >= s.count) {
            continue;
        }
        let m = P[H_BONES] + P[s.list + index] * 16u;
        let w = select(A[s.weights + k], ONE, s.mode == 1u);
        let terms = select(3u, 4u, translate);
        for (var j = 0u; j < 3u; j = j + 1u) {
            var product = ZERO;
            for (var r = 0u; r < terms; r = r + 1u) {
                var term: u32;
                if (r < 3u) {
                    term = x_mul(P[m + 4u * r + j], value[r]);
                } else {
                    term = P[m + 12u + j];
                }
                if (r == 0u) {
                    product = term;
                } else {
                    product = x_add(product, term);
                }
            }
            sum[j] = x_add(sum[j], x_mul(w, product));
        }
    }
    return sum;
}

// P of vertex_program: the point lights of the light record L for the normal n at the position p.
// LIGHT_POINTS_BY_DISTANCE: 1 / |o|^2 alone, the normal not read.
fn point_sum(L: u32, n: vec3<u32>, p: vec3<u32>) -> vec3<u32> {
    var weight = vec3<u32>(ZERO, ZERO, ZERO);
    let count = bitcast<i32>(P[L + L_POINT_COUNT]);
    let by_distance = (P[L + L_FLAGS] & LIGHT_POINTS_BY_DISTANCE) != 0u;
    for (var k = 0u; k < 3u; k = k + 1u) {
        if (i32(k) >= count) {
            break;
        }
        let o = sub3(load3(L + L_POINT_POSITION + k * 4u), p);
        let square = dot3(o, o);
        if (by_distance) {
            if (x_gt(square, ZERO)) {
                weight[k] = x_div(ONE, square);
            } else {
                weight[k] = LARGEST;
            }
        } else {
            let d = positive(dot3(o, n));
            if (d != ZERO && x_gt(square, ZERO)) {
                weight[k] = x_mul(d, x_div(ONE, square));
            }
        }
    }
    var out: vec3<u32>;
    let E = L + L_POINT_COLOR;
    for (var k = 0u; k < 3u; k = k + 1u) {
        out[k] = weighted(weight, E, k);
    }
    return out;
}

fn as_f32(bits: u32) -> f32 {
    return bitcast<f32>(bits);
}

// shape_blend of a position in the card's own floats.
fn shape_blend_real(v: vec4<f32>, j: u32, lanes: u32, s: Shape) -> vec4<f32> {
    let first = i32(2u * j) + s.shift;
    var out = v;
    for (var k = 0u; k < lanes; k = k + 1u) {
        var a = 0.0;
        var b = 0.0;
        if (first >= 0 && first < s.quadwords) {
            a = as_f32(A[s.base + u32(first) * 4u + k]);
        }
        if (first + 1 >= 0 && first + 1 < s.quadwords) {
            b = as_f32(A[s.base + u32(first + 1) * 4u + k]);
        }
        out[k] = a * as_f32(s.rest) + b * as_f32(s.f);
    }
    return out;
}

// skin of a position in the card's own floats.
fn skin_real(s: Skin, value: vec3<f32>) -> vec3<f32> {
    let limit = select(select(4u, 2u, s.mode == 2u), 1u, s.mode == 1u);
    var sum = vec3<f32>(0.0, 0.0, 0.0);
    for (var k = 0u; k < limit; k = k + 1u) {
        let index = (s.indices >> (k * 8u)) & 0xffu;
        if (index == 0xffu) {
            if (s.mode == 4u) {
                break;
            }
            continue;
        }
        if (index >= s.count) {
            continue;
        }
        let m = P[H_BONES] + P[s.list + index] * 16u;
        let w = select(as_f32(A[s.weights + k]), 1.0, s.mode == 1u);
        for (var j = 0u; j < 3u; j = j + 1u) {
            let product = ((as_f32(P[m + j]) * value.x + as_f32(P[m + 4u + j]) * value.y) + as_f32(P[m + 8u + j]) * value.z) +
                          as_f32(P[m + 12u + j]);
            sum[j] = sum[j] + w * product;
        }
    }
    return sum;
}

// row of a matrix of P in the card's own floats.
fn row_real(m: u32, j: u32, p: vec3<f32>) -> f32 {
    return ((as_f32(P[m + j]) * p.x + as_f32(P[m + 4u + j]) * p.y) + as_f32(P[m + 8u + j]) * p.z) + as_f32(P[m + 12u + j]);
}

// Writes the 8 words of a device vertex at vertex index at.
fn put_vertex(at: u32, words: array<u32, 8>) {
    var w = words;
    for (var k = 0u; k < 8u; k = k + 1u) {
        V[at * 8u + k] = w[k];
    }
}

// The ZrGpuSurface of an output vertex: the position of the frame before (x, y and q as their bit
// patterns), the position in the world, the normal's two words, the color before light and the
// identity (the item's key, or 0 for a vertex outside the clip volume).
fn put_surface(at: u32, motion: vec3<u32>, world: vec3<f32>, normal: vec2<u32>, base: u32, id: vec2<u32>) {
    let o = at * SURFACE_WORDS;
    M[o + 8u] = base;
    M[o + 9u] = id.x;
    M[o + 10u] = id.y;
    M[o] = motion.x;
    M[o + 1u] = motion.y;
    M[o + 2u] = motion.z;
    M[o + 3u] = bitcast<u32>(world.x);
    M[o + 4u] = bitcast<u32>(world.y);
    M[o + 5u] = bitcast<u32>(world.z);
    M[o + 6u] = normal.x;
    M[o + 7u] = normal.y;
}

// A lane of a unit vector as a signed 16-bit fraction, in the low 16 bits.
fn snorm16(v: f32) -> u32 {
    return u32(i32(round(clamp(v, -1.0, 1.0) * 32767.0))) & 0xffffu;
}

// The normal of stage_surface: n through the item's matrix of normals, brought to length 1, as
// the two words of four 16-bit fractions with where it came from in lane w. No normal when its
// length is 0 or not a number.
fn surface_normal(item: u32, n: vec3<f32>, kind: i32) -> vec2<u32> {
    let N = item + I_NORMAL_MATRIX;
    var t: vec3<f32>;
    for (var c = 0u; c < 3u; c = c + 1u) {
        t[c] = (n.x * as_f32(P[N + c]) + n.y * as_f32(P[N + 3u + c])) + n.z * as_f32(P[N + 6u + c]);
    }
    let square = (t.x * t.x + t.y * t.y) + t.z * t.z;
    if (!(square > 0.0) || !(square < 3.0e38)) {
        return vec2<u32>(0u, 0u);
    }
    let u = t * (1.0 / sqrt(square));
    return vec2<u32>(snorm16(u.x) | (snorm16(u.y) << 16u), snorm16(u.z) | (u32(kind) << 16u));
}

@compute @workgroup_size(64)
fn vertex_pass(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_id) lid: vec3<u32>,
               @builtin(num_workgroups) groups: vec3<u32>) {
    let g = wid.x + wid.y * groups.x;
    let v = g * 64u + lid.x;
    if (v >= P[H_VERTICES]) {
        return;
    }
    var run_index = P[P[H_GROUPS] + g];
    let run_count = P[H_RUN_COUNT];
    loop {
        if (run_index + 1u >= run_count || P[P[H_RUNS] + (run_index + 1u) * RUN_WORDS + R_FIRST] > v) {
            break;
        }
        run_index = run_index + 1u;
    }
    let R = P[H_RUNS] + run_index * RUN_WORDS;
    let i = v - P[R + R_FIRST];
    let n_run = P[R + R_COUNT];
    let item = P[H_ITEMS] + P[R + R_ITEM] * ITEM_WORDS;
    let view = P[H_VIEWS] + P[item + I_VIEW] * VIEW_WORDS;
    let flags = P[item + I_FLAGS];
    let M = P[H_MATERIALS] + P[R + R_MATERIAL] * MAT_WORDS;
    let L = P[H_LIGHTS] + select(P[item + I_LIGHT], P[M + M_LIGHT], P[M + M_LIGHT] != NONE) * LIGHT_WORDS;
    var X = NONE;
    if (P[item + I_EXTRA] != NONE) {
        X = P[H_ITEM_EXTRAS] + P[item + I_EXTRA] * IX_WORDS;
    }
    // The block record and the vertex's place in the block's arrays.
    let B = P[R + R_BLOCK];
    let j = P[R + R_LOCAL] + i;
    let second = P[R + R_SECOND];
    let second_kind = (P[R + R_MODES] >> 2u) & 3u;
    let ends_triangle = select(0u, 4u, i >= 2u);
    let flag_word = ends_triangle | (run_index << 12u);

    // The position, through the shape blend and the joints.
    let pa = A[B + B_POSITIONS] + j * 4u;
    var p = vec4<u32>(A[pa], A[pa + 1u], A[pa + 2u], A[pa + 3u]);
    let blend = (flags >> 12u) & 3u;
    let lanes = select(4u, 3u, (flags & FLAG_LANES3) != 0u);
    var shape: Shape;
    if (blend != 0u) {
        let quadwords = A[B + B_MORPH_QUADWORDS];
        shape.base = A[B + B_MORPH] + P[R + R_LOCAL] * quadwords * 4u;
        shape.quadwords = i32(n_run * quadwords);
        shape.shift = bitcast<i32>(P[X + X_SHAPE_SHIFT]);
        shape.f = P[X + X_SHAPE_FRACTION];
        shape.rest = P[X + X_SHAPE_REST];
    }
    // t and the normal go through the same shape blend and joints as the position: value 0 is the
    // position, value 1 the normal with t.
    var t = A[A[B + B_TEX_T] + j];
    let no = A[B + B_NORMALS];
    let has_normals = no != NONE;
    var n = vec3<u32>(ZERO, ZERO, ZERO);
    if (has_normals) {
        n = arena3(no + j * 3u);
    }
    var values = array<vec4<u32>, 2>(p, vec4<u32>(n, t));
    if (blend == 2u) {
        for (var s = 0u; s < 2u; s = s + 1u) {
            values[s] = shape_blend(values[s], select(i, n_run + i, s == 1u), lanes, shape);
        }
    }
    p = values[0];
    if (has_normals) {
        n = values[1].xyz;
    }
    t = values[1].w;
    let shaped = p;
    let skinned = (flags & FLAG_SKINNED) != 0u;
    var sk: Skin;
    if (skinned) {
        sk.indices = A[A[B + B_JOINT_INDICES] + j];
        sk.weights = A[B + B_JOINT_WEIGHTS] + j * 4u;
        sk.list = P[H_BONE_LISTS] + P[X + X_BONES];
        sk.count = P[X + X_BONE_COUNT];
        sk.mode = (flags >> 16u) & 7u;
        for (var s = 0u; s < select(1u, 2u, has_normals); s = s + 1u) {
            values[s] = vec4<u32>(skin(sk, values[s].xyz, s == 0u), values[s].w);
        }
        p = vec4<u32>(values[0].xyz, p.w);
        if (has_normals) {
            n = values[1].xyz;
        }
        if ((flags & FLAG_MIRROR) != 0u) {
            p.y = x_sub(ZERO, p.y);
        }
    }

    // The position for the face test.
    W[v * 3u] = p.x;
    W[v * 3u + 1u] = p.y;
    W[v * 3u + 2u] = p.z;

    // stage_positions: the clip product and the clip test.
    var clip: vec4<u32>;
    for (var r = 0u; r < 4u; r = r + 1u) {
        clip[r] = row(item + I_CLIP, r, p.x, p.y, p.z);
    }
    let x = clip.x;
    let y = clip.y;
    let z = clip.z;
    let w = clip.w;
    let limit = x_abs(w);
    let ax = x_abs(clip.x);
    let ay = x_abs(clip.y);
    let az = x_abs(clip.z);
    let w_nonzero = x_gt(limit, ZERO);
    var inside = w_nonzero;
    var direct_clip = false;
    let y_in = x_le(ay, limit);
    let z_in = x_le(az, limit);
    if ((flags & FLAG_NO_CLIP_TEST) == 0u) {
        // x and y may reach CLIP_GUARD times as far, and a vertex behind the camera or straddling
        // w = 0 is kept, as stage_positions's kClipGuard says.
        let side = x_mul(limit, CLIP_GUARD);
        let sides_in = x_le(ax, side) && x_le(ay, side);
        inside = sides_in && z_in && w_nonzero;
        // A vertex behind the camera or in front of the near plane (stage_positions).
        if (!inside && sides_in && w_nonzero && (x_gt(ZERO, w) || x_lt(clip.z, limit ^ 0x80000000u))) {
            inside = true;
        }
        // Zero dead-zone across w = 0: only when |w| is genuinely near zero and clip coordinates
        // are bounded (never drop a real non-zero w to 0, and restore early-out on off-screen
        // vertices).
        if (!inside && x_le(limit, DIRECT_CLIP_W)) {
            let bounded = x_le(ax, DIRECT_CLIP_BOUND) && x_le(ay, DIRECT_CLIP_BOUND) && x_le(az, DIRECT_CLIP_BOUND);
            let non_origin = x_gt(ax, ZERO) || x_gt(ay, ZERO) || x_gt(az, ZERO);
            if (bounded && non_origin && (x_le(w, ZERO) || x_le(clip.z, limit))) {
                inside = true;
                direct_clip = true;
            }
        }
    }
    // A vertex kept beyond the original's volume, plus widescreen side-guard flags (stage_ground_guard)
    // and trivial frustum half-space outcodes (triangle_pass).
    var beyond = 0u;
    if (inside) {
        let w_pos = x_gt(w, ZERO);
        if ((flags & FLAG_NO_CLIP_TEST) == 0u) {
            let x_in = x_le(ax, limit);
            if (!direct_clip && w_pos && x_in && y_in && z_in) {
                beyond = 16u;
            } else {
                if (direct_clip || !(x_in && y_in && z_in && w_nonzero)) {
                    beyond = beyond | 8u;
                }
                if (!w_pos && x_le(w, ZERO)) {
                    beyond = beyond | 128u;
                }
                let four_w = x_mul(FOUR, w);
                if (x_lt(clip.x, four_w ^ 0x80000000u)) {
                    beyond = beyond | 256u;
                }
                if (x_gt(clip.x, four_w)) {
                    beyond = beyond | 512u;
                }
                if (x_lt(clip.y, w ^ 0x80000000u)) {
                    beyond = beyond | 1024u;
                }
                if (x_gt(clip.y, w)) {
                    beyond = beyond | 2048u;
                }
                if (!direct_clip && w_pos && y_in && z_in) {
                    beyond = beyond | 16u;
                }
            }
        } else if (!direct_clip && w_pos && y_in && z_in) {
            beyond = beyond | 16u;
        }
        if (x_lt(clip.x, ZERO)) {
            beyond = beyond | 32u;
        } else if (x_gt(clip.x, ZERO)) {
            beyond = beyond | 64u;
        }
    }
    if (!inside) {
        var nothing: array<u32, 8>;
        put_vertex(v, nothing);
        put_surface(v, vec3<u32>(0u, 0u, 0u), vec3<f32>(0.0, 0.0, 0.0), vec2<u32>(0u, 0u), 0u, vec2<u32>(0u, 0u));
        if (second != NONE) {
            put_vertex(P[H_VERTICES] + second + i, nothing);
            put_surface(P[H_VERTICES] + second + i, vec3<u32>(0u, 0u, 0u), vec3<f32>(0.0, 0.0, 0.0), vec2<u32>(0u, 0u),
                        0u, vec2<u32>(0u, 0u));
        }
        F[v] = flag_word | 1u;
        return;
    }

    // The normal of the point lights of the rigid ADD highlight programs, before the
    // normalisation.
    let raw_normal = n;
    if ((flags & FLAG_NORMALIZE) != 0u && has_normals) {
        let square = dot3(n, n);
        if (x_gt(square, ZERO)) {
            let scale = x_div(ONE, x_sqrt(square));
            for (var r = 0u; r < 3u; r = r + 1u) {
                n[r] = x_mul(n[r], scale);
            }
        }
    }

    // stage_positions: the divide (or direct homogeneous clip coordinates at w ≈ 0), the screen
    // position, the depth, s, t and the fog.
    let raised = (P[H_FLAGS] & 1u) != 0u;
    var q = ZERO;
    var screen = vec3<u32>(ZERO, ZERO, ZERO);
    var drawn = vec2<u32>(0u, 0u);
    var depth_out = ZERO;
    let depth_offset = P[M + M_DEPTH_OFFSET];
    if (direct_clip) {
        screen.x = x_mul(clip.x, P[view]);
        screen.y = x_mul(clip.y, P[view + 1u]);
        var z_off = P[view + 5u];
        if (depth_offset != ZERO) {
            z_off = x_add(z_off, depth_offset);
        }
        depth_out = x_add(x_mul(clip.z, P[view + 2u]), x_mul(w, z_off));
    } else {
        q = x_div(ONE, w);
        for (var r = 0u; r < 3u; r = r + 1u) {
            // The map program's move toward the camera: the offset plus 4 first, as the console sums them.
            var offset = P[view + 3u + r];
            if (r == 2u && depth_offset != ZERO) {
                offset = x_add(offset, depth_offset);
            }
            screen[r] = x_add(x_mul(x_mul(clip[r], q), P[view + r]), offset);
        }
        let sz = screen.z;
        if (!raised) {
            let lo = 0xcb800000u; // -16777216.0
            let hi = 0x4b800000u; // 16777216.0
            let sixteen = 0x41800000u;
            for (var r = 0u; r < 2u; r = r + 1u) {
                var clamped = screen[r];
                if (!x_gt(clamped, lo)) {
                    clamped = lo;
                }
                if (x_gt(clamped, hi)) {
                    clamped = hi;
                }
                drawn[r] = x_to_i32(x_mul(clamped, sixteen)) - P[view + 6u + r];
            }
        }
        let depth_in_range = x_gt(w, ZERO) && x_le(ZERO, sz) && x_lt(sz, F16777215);
        if (depth_in_range) {
            depth_out = x_from_i32(x_depth(sz));
        } else {
            depth_out = sz;
        }
    }
    let sx = screen.x;
    let sy = screen.y;
    // s and t: the projected texture (x and y in the projector's space fitted into the window), the
    // copy of the picture (the place on the screen of a point near the vertex, ZrScreenSampleParams,
    // fitted into the window) or the coordinates with the UV scroll through the map.
    let projected = (flags & FLAG_PROJECTOR) != 0u;
    let screen_sampled = (flags & FLAG_SCREEN_SAMPLE) != 0u;
    let st = vec2<u32>(p.w, t);
    var sampled = vec2<u32>(ZERO, ZERO);
    if (screen_sampled) {
        let LC = L + L_CAMERA;
        let half = 0xbf000000u; // -0.5
        let h = x_add(x_add(x_mul(x_sub(P[LC], p.x), x_mul(n.x, half)), x_mul(x_sub(P[LC + 1u], p.y), x_mul(n.y, half))),
                      x_mul(x_sub(P[LC + 2u], p.z), x_mul(n.z, half)));
        let d = vec3<u32>(x_sub(p.x, P[LC]), x_sub(p.y, P[LC + 1u]), x_sub(p.z, P[LC + 2u]));
        let square = x_add(x_add(x_mul(d.x, d.x), x_mul(d.y, d.y)), x_mul(d.z, d.z));
        let r = select(ZERO, x_div(ONE, x_sqrt(square)), x_gt(square, ZERO));
        var e: vec3<u32>;
        for (var k = 0u; k < 3u; k = k + 1u) {
            e[k] = x_add(x_add(x_mul(x_mul(n[k], h), r), x_mul(d[k], r)), p[k]);
        }
        let ew = row(item + I_CLIP, 3u, e.x, e.y, e.z);
        let eq = select(ZERO, x_div(ONE, ew), x_gt(x_abs(ew), ZERO));
        for (var k = 0u; k < 2u; k = k + 1u) {
            sampled[k] = x_add(x_mul(x_mul(row(item + I_CLIP, k, e.x, e.y, e.z), eq), P[view + k]), P[view + 3u + k]);
        }
    }
    var mapped: vec2<u32>;
    for (var r = 0u; r < 2u; r = r + 1u) {
        var value: u32;
        var scale: u32;
        var offset: u32;
        if (screen_sampled) {
            value = sampled[r];
            scale = P[X + X_PROJECTION_WINDOW + 2u * r + 1u];
            offset = P[X + X_PROJECTION_WINDOW + 2u * r];
        } else if (projected) {
            value = row(X + X_PROJECTOR, r, p.x, p.y, p.z);
            scale = P[X + X_PROJECTION_WINDOW + 2u * r + 1u];
            offset = P[X + X_PROJECTION_WINDOW + 2u * r];
        } else {
            value = x_add(st[r], P[M + M_SCROLL + r]);
            scale = P[M + M_MAP + 2u * r];
            offset = P[M + M_MAP + 2u * r + 1u];
        }
        mapped[r] = x_add(x_mul(value, scale), offset);
    }
    let vs = mapped.x;
    let vt = mapped.y;
    var fog_byte = 255u;
    if ((flags & FLAG_NO_FOG) == 0u) {
        if ((flags & FLAG_FOG_CONSTANT) != 0u) {
            fog_byte = P[item + I_FOG_BYTE];
        } else {
            var fog = P[item + I_FOG + 1u];
            if (!direct_clip && x_gt(w, ZERO)) {
                fog = x_add(P[item + I_FOG + 2u], x_mul(P[item + I_FOG + 3u], q));
                if (x_lt(fog, P[item + I_FOG])) {
                    fog = P[item + I_FOG];
                }
                if (x_gt(fog, P[item + I_FOG + 1u])) {
                    fog = P[item + I_FOG + 1u];
                }
            }
            fog_byte = x_clamp_byte(fog);
        }
    }

    // stage_colors and vertex_program.
    var program = (flags >> 8u) & 3u;
    var fade = ONE;
    // The color of the second strip of a routine of the six-light program.
    var six_second = 0u;
    // The emboss routine of either program, which has no fade by the plane.
    var emboss = false;
    let front = (flags & FLAG_FRONT_PROGRAMS) != 0u;
    let add_rigid = (flags & FLAG_ADD_RIGID) != 0u;
    let alpha_limit = select(F128, F110, (flags & FLAG_ALPHA110) != 0u);
    var rgba = 0u;
    var highlight = 0u;
    // The color before light of stage_surface's base_color, in the card's own floats.
    var base = 0x808080u;
    var in_lights = vec3<u32>(ZERO, ZERO, ZERO);
    var mirrored = vec3<u32>(ZERO, ZERO, ZERO);
    if ((flags & FLAG_FLAT) != 0u) {
        rgba = P[item + I_FLAT_COLOR];
    } else {
        // vertex_color.
        var c: vec4<u32>;
        let kind = A[B + B_COLOR_KIND];
        if (kind == 1u) {
            let co = A[B + B_COLORS] + j * 4u;
            c = vec4<u32>(A[co], A[co + 1u], A[co + 2u], A[co + 3u]);
        } else if (kind >= 2u) {
            let packed = A[A[B + B_COLORS] + j];
            for (var k = 0u; k < 4u; k = k + 1u) {
                var b = (packed >> (k * 8u)) & 0xffu;
                if (kind == 3u) {
                    b = u32(i32(b << 24u) >> 24u);
                }
                c[k] = x_from_i32(b);
            }
        } else {
            c = vec4<u32>(F128, F128, F128, F128);
        }
        if (blend == 1u) {
            c = shape_blend(c, i, lanes, shape);
        }
        let lit = (flags & FLAG_LIT) != 0u;
        let six_split = P[L + L_PROGRAM] == LIGHT_PROGRAM_SIX_SPLIT;
        // The field program: its routines, and its emboss routine, which is the second program's
        // (split: the lights 3 to 5 and the split ambient).
        let field_lit = lit && P[L + L_PROGRAM] == LIGHT_PROGRAM_FIELD;
        let six_program = P[M + M_SIX_PROGRAM];
        emboss = six_program == SIX_EMBOSS && has_normals && (!lit || six_split || field_lit);
        let field_routines = field_lit && !emboss;
        let split = six_split || (field_lit && emboss);
        // alpha_fade: the alpha by the distance from the plane past the start, held to 0 to the length,
        // and the fade factor beside it. The field program fades in its own order, below.
        if ((flags & FLAG_ALPHA_FADE) != 0u && !emboss && !field_routines) {
            let FX = X + X_FADE;
            var d = x_sub(x_add(dot3(load3(FX), p.xyz), P[FX + 3u]), P[FX + 4u]);
            c.w = x_mul(c.w, P[FX + 6u]);
            d = positive(d);
            d = select(P[FX + 5u], d, x_lt(d, P[FX + 5u]));
            c.w = x_mul(c.w, d);
            fade = x_mul(P[FX + 6u], d);
        }
        // The programs and routines that use the direction mirrored at the normal (m), and the
        // distance from the camera, which distance_fade and m share.
        if (lit && (six_split || field_lit) && has_normals && six_program >= 1u && six_program <= 3u) {
            program = PROGRAM_SIX_HIGHLIGHT + six_program - 1u;
        }
        // The field program has no routines by the variant: they are its LIGHT routine.
        if (field_routines && program < PROGRAM_SIX_HIGHLIGHT) {
            program = PROGRAM_LIGHT;
        }
        if (lit && emboss) {
            program = PROGRAM_SIX_EMBOSS;
        }
        let environment = !lit && has_normals && six_program == 3u;
        let point_highlight = !lit && has_normals && six_program == 5u;
        let mirrors = environment || point_highlight || (lit && program != PROGRAM_LIGHT);
        let distance_fade = P[M + M_DISTANCE_FADE + 1u] != ZERO;
        var to_camera = vec3<u32>(ZERO, ZERO, ZERO);
        var square = ZERO;
        var root = ZERO;
        if (mirrors || distance_fade) {
            to_camera = sub3(load3(L + L_CAMERA), p.xyz);
            square = dot3(to_camera, to_camera);
            root = x_sqrt(square);
        }
        // distance_fade: past the start (the whole part of the distance from the camera less the
        // start above 0), the alpha times 1 - |distance - start| / range, held at 0.
        if (distance_fade) {
            let past = x_sub(root, P[M + M_DISTANCE_FADE]);
            if (i32(x_to_i32(past)) > 0) {
                let keep = x_sub(ONE, x_div(x_abs(past), P[M + M_DISTANCE_FADE + 1u]));
                c.w = x_mul(c.w, positive(keep));
            }
        }
        base = 0u;
        for (var k = 0u; k < 3u; k = k + 1u) {
            var factor = 128.0 * as_f32(P[M + M_MULTIPLY + k]);
            if ((flags & FLAG_LIT) != 0u) {
                factor = as_f32(c[k]) * as_f32(P[M + M_COLOR + k]);
            }
            var lane = 0u;
            if ((flags & FLAG_PIXEL_LIGHT) != 0u) {
                // pixel_light_color: the vertex color itself, rounded.
                let v = as_f32(c[k]);
                if (v >= 254.5) {
                    lane = 255u;
                } else if (v > 0.0) {
                    lane = u32(v + 0.5);
                }
            } else if (factor >= 255.0) {
                lane = 255u;
            } else if (factor > 0.0) {
                lane = u32(factor);
            }
            base = base | (lane << (k * 8u));
        }
        // Lane w: 255 for the lit programs, the class of the surface (stage_surface).
        if ((flags & FLAG_LIT) != 0u) {
            base = base | 0xFF000000u;
        }
        // The normal from the table by the vertex's index, for the point lights and the hard step
        // of a block without normals.
        var has_table = false;
        var table_normal = vec3<u32>(ZERO, ZERO, ZERO);
        let ni = A[B + B_NORMAL_INDICES];
        if (!has_normals && ni != NONE && (flags & (FLAG_POINT_LIGHTS | FLAG_HARD_STEP)) != 0u) {
            let address = ni + j;
            let index = (A[address >> 2u] >> ((address & 3u) * 8u)) & 0xffu;
            if (index < NORMAL_TABLE_SIZE) {
                has_table = true;
                table_normal = load3(P[H_NORMAL_TABLE] + index * 3u);
            }
        }
        var points = vec3<u32>(ZERO, ZERO, ZERO);
        if ((flags & FLAG_POINT_LIGHTS) != 0u &&
            (has_normals || has_table || (P[L + L_FLAGS] & LIGHT_POINTS_BY_DISTANCE) != 0u)) {
            let point_normal = select(table_normal, select(n, raw_normal, (flags & FLAG_RAW_POINT_NORMALS) != 0u), has_normals);
            points = point_sum(L, point_normal, p.xyz);
        }
        if ((flags & FLAG_HARD_STEP) != 0u && (has_normals || has_table)) {
            // No color where the normal turns away from the first light direction.
            if (!x_gt(dot3(select(table_normal, n, has_normals), load3(L + L_DIRECTION)), ZERO)) {
                c = vec4<u32>(ZERO, ZERO, ZERO, c.w);
            }
        }
        if (mirrors) {
            let r = select(ZERO, x_div(ONE, root), x_gt(square, ZERO));
            let along = dot3(n, to_camera);
            for (var k = 0u; k < 3u; k = k + 1u) {
                let a = x_mul(n[k], along);
                mirrored[k] = x_sub(x_add(x_mul(a, r), x_mul(a, r)), x_mul(to_camera[k], r));
            }
        }
        if (environment) {
            // The environment routine of the vertex colour program: the first strip c g without the
            // point lights, the second the same color (held to 255) plus them, and m for its
            // coordinates.
            program = PROGRAM_SIX_ENVIRONMENT;
            for (var k = 0u; k < 3u; k = k + 1u) {
                let lane = x_lane_min(x_mul(c[k], P[M + M_MULTIPLY + k]), F255);
                rgba = rgba | (x_color_byte(lane, F255) << (k * 8u));
                six_second = six_second | (x_color_byte(x_add(points[k], lane), F255) << (k * 8u));
            }
            let alpha_byte = x_color_byte(x_mul(c[3], P[M + M_MULTIPLY + 3u]), F255);
            rgba = rgba | (alpha_byte << 24u);
            six_second = six_second | (alpha_byte << 24u);
        } else if (point_highlight) {
            // The point highlight of the vertex colour program: (c S) q, q from m and the direction to
            // the material's point, squared the material's number of times.
            let o = sub3(load3(M + M_POINT), p.xyz);
            let o_square = x_add(x_add(x_mul(o.x, o.x), x_mul(o.y, o.y)), x_mul(o.z, o.z));
            let o_r = select(ZERO, x_div(ONE, x_sqrt(o_square)), x_gt(o_square, ZERO));
            let to_point = vec3<u32>(x_mul(o.x, o_r), x_mul(o.y, o_r), x_mul(o.z, o_r));
            var q = positive(dot3(mirrored, to_point));
            for (var step = 0u; step < P[M + M_SQUARINGS]; step = step + 1u) {
                q = x_mul(q, q);
            }
            for (var k = 0u; k < 3u; k = k + 1u) {
                rgba = rgba | (x_color_byte(x_mul(x_mul(c[k], P[M + M_SPECULAR + k]), q), F255) << (k * 8u));
            }
            rgba = rgba | (x_color_byte(x_mul(c[3], P[M + M_MULTIPLY + 3u]), F255) << 24u);
        } else if (emboss && !lit) {
            // The emboss routine of the vertex colour program: c plus the point lights held to 255,
            // the alpha c g.
            for (var k = 0u; k < 3u; k = k + 1u) {
                rgba = rgba | (x_color_byte(x_add(c[k], points[k]), F255) << (k * 8u));
            }
            rgba = rgba | (x_color_byte(x_mul(c[3], P[M + M_MULTIPLY + 3u]), F255) << 24u);
        } else if (!lit) {
            for (var k = 0u; k < 3u; k = k + 1u) {
                rgba = rgba | (x_color_byte(x_add(x_mul(c[k], P[M + M_MULTIPLY + k]), points[k]), F255) << (k * 8u));
            }
            rgba = rgba | (x_color_byte(x_mul(c[3], P[M + M_MULTIPLY + 3u]), F255) << 24u);
        } else {
            // D: the weights of the directional lights 0 to 2, and of 3 to 5 for the program of six
            // lights and the split ambient.
            var weight = vec3<u32>(ZERO, ZERO, ZERO);
            var more = vec3<u32>(ZERO, ZERO, ZERO);
            if (has_normals) {
                for (var k = 0u; k < select(3u, 6u, split); k = k + 1u) {
                    let direction = L + select(L_DIRECTION + k * 4u, L_DIRECTION_MORE + (k - 3u) * 4u, k >= 3u);
                    let w = positive(dot3(n, load3(direction)));
                    if (k < 3u) {
                        weight[k] = w;
                    } else {
                        more[k - 3u] = w;
                    }
                }
            }
            var diffuse = vec3<u32>(ZERO, ZERO, ZERO);
            let C = L + L_COLOR;
            var split_upper = vec3<u32>(ZERO, ZERO, ZERO);
            var split_lower = vec3<u32>(ZERO, ZERO, ZERO);
            if (!field_routines) {
                // The program of six lights and the split ambient, in its order of sums: the lights 3 to
                // 5 with the upper ambient times h, and the lights 0 to 2 with the lower ambient times
                // 1 - h.
                var h = HALF;
                var low = ZERO;
                if (split) {
                    if (has_normals) {
                        h = x_mul(x_add(dot3(n, load3(L + L_SPLIT_AXIS)), ONE), HALF);
                    }
                    low = x_add(x_mul(h, 0xbf800000u), ONE);
                }
                let need_split_diffuse = split && program != PROGRAM_LIGHT && program < PROGRAM_SIX_HIGHLIGHT;
                for (var k = 0u; k < 3u; k = k + 1u) {
                    // Half 0: the lights 0 to 2 and the lower ambient, half 1: the lights 3 to 5 and the
                    // upper ambient.
                    var lower_sum = ZERO;
                    var upper_sum = ZERO;
                    for (var half = 0u; half < select(1u, 2u, split); half = half + 1u) {
                        let upper = half == 1u;
                        let sum = weighted(select(weight, more, upper), select(C, L + L_COLOR_MORE, upper), k);
                        var value = sum;
                        if (split) {
                            let ambient = x_mul(select(low, h, upper), P[select(L + L_AMBIENT_LOWER, L + L_AMBIENT, upper) + k]);
                            value = x_add(sum, ambient);
                        }
                        if (upper) {
                            upper_sum = value;
                        } else {
                            lower_sum = value;
                        }
                    }
                    if (split) {
                        split_upper[k] = upper_sum;
                        split_lower[k] = lower_sum;
                        if (need_split_diffuse) {
                            diffuse[k] = x_add(split_upper[k], split_lower[k]);
                        }
                    } else {
                        diffuse[k] = x_add(x_mul(lower_sum, P[M + M_COLOR + k]), P[L + L_AMBIENT + k]);
                    }
                }
            }
            let diffuse_alpha = P[M + M_COLOR + 3u];
            var alpha = x_mul(diffuse_alpha, c[3]);
            // The color of each lane by the program.
            var shine = vec3<u32>(ZERO, ZERO, ZERO);
            var power = vec3<u32>(ZERO, ZERO, ZERO);
            if (program != PROGRAM_LIGHT) {
                // m, d and H: mirrored, computed above.
                let squarings = P[M + M_SQUARINGS];
                for (var k = 0u; k < 3u; k = k + 1u) {
                    in_lights[k] = dot3(mirrored, load3(L + L_DIRECTION + k * 4u));
                    var q2 = positive(in_lights[k]);
                    // A zero stays zero when it is squared: the loop stops there.
                    for (var step = 0u; step < squarings && q2 != ZERO; step = step + 1u) {
                        q2 = x_mul(q2, q2);
                    }
                    power[k] = q2;
                }
                if (!field_routines) {
                    for (var k = 0u; k < 3u; k = k + 1u) {
                        shine[k] = weighted(power, C, k);
                    }
                }
            }
            let spec = M + M_SPECULAR;
            let fade_specular = program == PROGRAM_SIX_STRIP && P[M + M_FADE_SPECULAR] != 0u;
            let two_strips = program == PROGRAM_TWO_STRIPS && program < PROGRAM_SIX_HIGHLIGHT;
            if (two_strips) {
                // ADD multiplies the highlight by S and then by c, the others multiply c by S first.
                highlight = select(x_color_byte(c[3], F128), 128u, front) << 24u;
            }
            for (var k = 0u; k < 3u; k = k + 1u) {
                var value = ZERO;
                var six_lane = ZERO;
                var highlight_lane = ZERO;
                if (field_routines) {
                    // The field program in the console's order (ZR_LIGHT_PROGRAM_FIELD of zr_scene.h).
                    if (program == PROGRAM_LIGHT) {
                        // (((C0 c) w0 + (C1 c) w1) + (C2 c) w2) + A c.
                        var acc = ZERO;
                        for (var e = 0u; e < 3u; e = e + 1u) {
                            let prod = x_mul(weight[e], x_mul(P[C + 4u * e + k], c[k]));
                            if (e == 0u) {
                                acc = prod;
                            } else {
                                acc = x_add(acc, prod);
                            }
                        }
                        value = x_add(acc, x_mul(P[L + L_AMBIENT + k], c[k]));
                    } else {
                        // min(D c, 255) with D = ((C0 w0 + C1 w1) + C2 w2) + A, and
                        // H = ((C0 (c S)) q0 + (C1 (c S)) q1) + (C2 (c S)) q2.
                        let held = x_lane_min(x_mul(x_add(weighted(weight, C, k), P[L + L_AMBIENT + k]), c[k]), F255);
                        if (program == PROGRAM_SIX_ENVIRONMENT) {
                            value = held;
                            six_lane = c[k];
                        } else {
                            let cs = x_mul(c[k], P[spec + k]);
                            var h_sum = ZERO;
                            for (var e = 0u; e < 3u; e = e + 1u) {
                                let prod = x_mul(power[e], x_mul(P[C + 4u * e + k], cs));
                                if (e == 0u) {
                                    h_sum = prod;
                                } else {
                                    h_sum = x_add(h_sum, prod);
                                }
                            }
                            if (program == PROGRAM_SIX_HIGHLIGHT) {
                                value = x_add(h_sum, held);
                            } else {
                                value = held;
                            }
                            six_lane = h_sum;
                        }
                    }
                } else if (program == PROGRAM_LIGHT) {
                    if (split) {
                        // That program sums the upper half times c, the point lights and the lower half times c.
                        let upper = x_mul(split_upper[k], c[k]);
                        let lower = x_mul(split_lower[k], c[k]);
                        value = x_add(x_add(upper, points[k]), lower);
                    } else {
                        value = x_add(points[k], x_mul(diffuse[k], c[k]));
                    }
                } else if (program >= PROGRAM_SIX_HIGHLIGHT) {
                    // The routines of the six-light program by material.
                    let upper = x_mul(split_upper[k], c[k]);
                    let lower = x_mul(split_lower[k], c[k]);
                    var specular = P[spec + k];
                    if (fade_specular) {
                        specular = x_mul(specular, fade);
                    }
                    let shine_by = x_mul(shine[k], x_mul(c[k], specular));
                    if (program == PROGRAM_SIX_STRIP) {
                        value = x_add(x_add(lower, points[k]), upper);
                        six_lane = shine_by;
                    } else if (program == PROGRAM_SIX_EMBOSS) {
                        // The emboss routine has no point lights.
                        value = x_add(shine_by, x_lane_min(x_add(lower, upper), F255));
                    } else {
                        value = x_add(x_add(shine_by, points[k]), x_lane_min(x_add(lower, upper), F255));
                        six_lane = c[k];
                    }
                } else {
                    let lit_color = x_mul(diffuse[k], c[k]);
                    let shined = x_mul(shine[k], P[spec + k]);
                    if (front) {
                        // The rigid ADD front face programs.
                        if (program != PROGRAM_TWO_STRIPS) {
                            let shined_held = x_mul(x_lane_min(shined, ONE), F128);
                            value = x_add(x_add(points[k], shined_held), lit_color);
                        } else {
                            value = x_add(points[k], lit_color);
                            highlight_lane = x_mul(x_mul(shine[k], P[M + M_SPECULAR_COLOR + k]), F128);
                        }
                    } else if (add_rigid && program == PROGRAM_HIGHLIGHT) {
                        let shined_by = x_mul(shined, c[k]);
                        value = x_add(x_add(points[k], shined_by), x_mul(x_lane_min(diffuse[k], ONE), c[k]));
                    } else if (add_rigid && program == PROGRAM_REFLECTION) {
                        let shined_held = x_mul(x_lane_min(shined, ONE), F128);
                        value = x_add(x_add(points[k], shined_held), x_lane_min(x_lane_min(lit_color, F255), F128));
                    } else if (program == PROGRAM_TWO_STRIPS) {
                        value = x_add(points[k], lit_color);
                        if (add_rigid) {
                            highlight_lane = x_mul(shined, c[k]);
                        } else {
                            highlight_lane = x_mul(shine[k], x_mul(c[k], P[spec + k]));
                        }
                    } else {
                        // The highlight and reflection programs of ENV, PLAIN and ADD_ENV.
                        let shined_by = x_mul(shined, select(c[k], F128, program == PROGRAM_REFLECTION));
                        let held = x_lane_min(lit_color, F255);
                        if ((flags & FLAG_ADD_SKINNED) != 0u) {
                            value = x_add(x_add(points[k], shined_by), held);
                        } else {
                            value = x_add(held, shined_by);
                        }
                    }
                }
                rgba = rgba | (x_color_byte(value, F255) << (k * 8u));
                if (program >= PROGRAM_SIX_HIGHLIGHT) {
                    six_second = six_second | (x_color_byte(six_lane, F255) << (k * 8u));
                }
                if (two_strips) {
                    highlight = highlight | (x_color_byte(highlight_lane, F255) << (k * 8u));
                }
            }
            if (add_rigid && program == PROGRAM_HIGHLIGHT && !front && !field_routines) {
                alpha = x_mul(x_lane_min(diffuse_alpha, ONE), c[3]);
            }
            // The field program: the fade by the plane after the material alpha, the LIGHT routine
            // with the length l for the plane's c (the console's defect) unless LIGHT_FIX_FADE_PLANE.
            if (field_routines && (flags & FLAG_ALPHA_FADE) != 0u) {
                let FX = X + X_FADE;
                let kept_defect = program == PROGRAM_LIGHT && (P[L + L_FLAGS] & LIGHT_FIX_FADE_PLANE) == 0u;
                let kz = select(P[FX + 2u], P[FX + 5u], kept_defect);
                var d = x_sub(x_add(dot3(vec3<u32>(P[FX], P[FX + 1u], kz), p.xyz), P[FX + 3u]), P[FX + 4u]);
                alpha = x_mul(alpha, P[FX + 6u]);
                d = positive(d);
                d = select(P[FX + 5u], d, x_lt(d, P[FX + 5u]));
                alpha = x_mul(alpha, d);
            }
            let alpha_byte = x_color_byte(alpha, select(alpha_limit, F255, field_routines));
            rgba = rgba | (alpha_byte << 24u);
            six_second = six_second | (alpha_byte << 24u);
        }
    }

    // The device vertex of convert: x / 16 and y / 16 are exact, as is the depth's float.
    // A direct_clip vertex (q = 0) already carries homogeneous clip-space coordinates (ox, oy, oz).
    var out: array<u32, 8>;
    let unrounded = vec2<u32>(sx, sy);
    if (direct_clip) {
        out[0] = sx;
        out[1] = sy;
    } else {
        for (var r = 0u; r < 2u; r = r + 1u) {
            // A raised internal resolution: the drawing offset is taken off the unrounded position,
            // as stage_positions does it then.
            let sixteenths = x_mul(x_from_i32(select(drawn[r], P[view + 6u + r], raised)), 0x3d800000u);
            if (raised) {
                out[r] = x_sub(unrounded[r], sixteenths);
            } else {
                out[r] = sixteenths;
            }
        }
        // The frame's offset, after the cut to sixteenths, only when it is not 0 (adding 0 would turn
        // -0 into 0). The silhouette draws into an auxiliary target and keeps its place.
        let jitter = vec2<f32>(as_f32(P[H_JITTER]), as_f32(P[H_JITTER + 1u]));
        let jittered = (jitter.x != 0.0 || jitter.y != 0.0) && (flags & FLAG_NO_CLIP_TEST) == 0u;
        if (jittered) {
            for (var r = 0u; r < 2u; r = r + 1u) {
                out[r] = x_add(out[r], P[H_JITTER + r]);
            }
        }
    }
    out[2] = depth_out;
    out[3] = q;
    out[4] = vs;
    out[5] = vt;
    out[6] = rgba;
    out[7] = P[P[H_FOG] + fog_byte];
    put_vertex(v, out);

    // The position in the frame before: where the vertex is drawn now plus the difference between
    // the positions with their fraction of the frame before and of now.
    var motion = vec3<u32>(0u, 0u, 0u);
    if ((P[H_FLAGS] & H_FLAG_MOTION) != 0u) {
    let previous = P[P[H_PREVIOUS] + P[R + R_ITEM]];
    if (previous != NONE && !direct_clip) {
        let PR = P[H_PREVIOUS_RECORDS] + previous * PREVIOUS_WORDS;
        let pflags = P[PR + PV_FLAGS];
        var pp = vec3<f32>(as_f32(p.x), as_f32(p.y), as_f32(p.z));
        if ((pflags & PV_FLAG_POSE) == 0u) {
            pp = vec3<f32>(as_f32(shaped.x), as_f32(shaped.y), as_f32(shaped.z));
            if ((pflags & PV_FLAG_BLEND) != 0u) {
                var before = shape;
                before.shift = bitcast<i32>(P[PR + PV_SHAPE_SHIFT]);
                before.f = P[PR + PV_SHAPE_FRACTION];
                before.rest = P[PR + PV_SHAPE_REST];
                let raw = vec4<f32>(as_f32(A[pa]), as_f32(A[pa + 1u]), as_f32(A[pa + 2u]), as_f32(A[pa + 3u]));
                pp = shape_blend_real(raw, i, lanes, before).xyz;
            }
            if (skinned) {
                var before = sk;
                before.list = P[H_BONE_LISTS] + P[PR + PV_BONES];
                before.count = P[PR + PV_BONE_COUNT];
                pp = skin_real(before, pp);
                if ((pflags & PV_FLAG_MIRROR) != 0u) {
                    pp.y = -pp.y;
                }
            }
        }
        let bx = row_real(PR + PV_CLIP, 0u, pp);
        let by = row_real(PR + PV_CLIP, 1u, pp);
        let bw = row_real(PR + PV_CLIP, 3u, pp);
        if (bw > 0.0) {
            let bq = 1.0 / bw;
            let bsx = clamp(bx * bq * as_f32(P[PR + PV_SCALE]) + as_f32(P[PR + PV_OFFSET]), -16777216.0, 16777216.0);
            let bsy = clamp(by * bq * as_f32(P[PR + PV_SCALE + 1u]) + as_f32(P[PR + PV_OFFSET + 1u]), -16777216.0, 16777216.0);
            let before_x = bsx - f32(bitcast<i32>(P[PR + PV_ORIGIN])) * 0.0625;
            let before_y = bsy - f32(bitcast<i32>(P[PR + PV_ORIGIN + 1u])) * 0.0625;
            let now_x = as_f32(sx) - f32(bitcast<i32>(P[view + 6u])) * 0.0625;
            let now_y = as_f32(sy) - f32(bitcast<i32>(P[view + 7u])) * 0.0625;
            // out[0] and out[1] carry the frame's offset, so the motion leaves it out.
            let mx = as_f32(out[0]) + (before_x - now_x);
            let my = as_f32(out[1]) + (before_y - now_y);
            if (mx == mx && my == my) {
                motion = vec3<u32>(bitcast<u32>(mx), bitcast<u32>(my), bitcast<u32>(bq));
            }
        }
    }
    }
    // stage_surface: where the vertex lies in the world and which way its surface faces there.
    let wp = vec3<f32>(as_f32(p.x), as_f32(p.y), as_f32(p.z));
    let WM = item + I_WORLD;
    var world: vec3<f32>;
    for (var c = 0u; c < 3u; c = c + 1u) {
        world[c] = ((wp.x * as_f32(P[WM + c]) + wp.y * as_f32(P[WM + 3u + c])) + wp.z * as_f32(P[WM + 6u + c])) +
                   as_f32(P[WM + 9u + c]);
    }
    var normal = vec2<u32>(0u, 0u);
    let mirror_sign = select(1.0, -1.0, (flags & FLAG_MIRROR) != 0u);
    if (has_normals) {
        let rn = vec3<f32>(as_f32(raw_normal.x), as_f32(raw_normal.y), as_f32(raw_normal.z));
        normal = surface_normal(item, vec3<f32>(rn.x, rn.y * mirror_sign, rn.z), NORMAL_VERTEX);
    } else if (A[B + B_NORMAL_INDICES] != NONE) {
        let address = A[B + B_NORMAL_INDICES] + j;
        let index = (A[address >> 2u] >> ((address & 3u) * 8u)) & 0xffu;
        if (index < NORMAL_TABLE_SIZE) {
            let tn = load3(P[H_NORMAL_TABLE] + index * 3u);
            let table_n = vec3<f32>(as_f32(tn.x), as_f32(tn.y), as_f32(tn.z));
            normal = surface_normal(item, vec3<f32>(table_n.x, table_n.y * mirror_sign, table_n.z), NORMAL_TABLE);
        }
    }
    let id = vec2<u32>(P[item + I_KEY], P[item + I_KEY + 1u]);
    put_surface(v, motion, world, normal, base, id);
    // stage_plane_drop: bit 1 of the flag word drops the triangle that ends at a vertex beyond the
    // planes.
    var dropped = 0u;
    if ((flags & FLAG_PLANE_DROP) != 0u) {
        var at: vec3<u32>;
        for (var c = 0u; c < 3u; c = c + 1u) {
            at[c] = x_add(dot3(p.xyz, vec3<u32>(P[WM + c], P[WM + 3u + c], P[WM + 6u + c])), P[WM + 9u + c]);
        }
        let PL = X + X_PLANES;
        // The first plane is moved by -0.01 before its distance is added.
        var side: vec2<u32>;
        for (var k = 0u; k < 2u; k = k + 1u) {
            let along = dot3(load3(PL + 4u * k), at);
            side[k] = x_add(select(along, x_add(along, 0xbc23d70au), k == 0u), P[PL + 4u * k + 3u]);
        }
        if (!(x_lt(side[0], ZERO) && x_lt(side[1], ZERO))) {
            dropped = 2u;
        }
    }
    // stage_facing_drop: the same bit for a vertex whose normal turns away from the direction or from
    // the centre.
    if ((flags & FLAG_FACING_DROP) != 0u) {
        var facing = raw_normal;
        var has_facing = has_normals;
        if (!has_normals && A[B + B_NORMAL_INDICES] != NONE) {
            let address = A[B + B_NORMAL_INDICES] + j;
            let index = (A[address >> 2u] >> ((address & 3u) * 8u)) & 0xffu;
            if (index < NORMAL_TABLE_SIZE) {
                facing = load3(P[H_NORMAL_TABLE] + index * 3u);
                has_facing = true;
            }
        }
        if (has_facing) {
            let FD = X + X_FACING;
            // toward = facing . direction, centre = (centre - p) . facing.
            var side: vec2<u32>;
            for (var k = 0u; k < 2u; k = k + 1u) {
                let a = select(facing, sub3(load3(FD + 4u), p.xyz), k == 1u);
                let b = select(load3(FD), facing, k == 1u);
                side[k] = dot3(a, b);
            }
            if (x_lt(side[0], ZERO) || x_lt(side[1], ZERO)) {
                dropped = 2u;
            }
        }
    }
    F[v] = flag_word | dropped | beyond;

    // The second strip: the same vertex with the highlight's color, or with the reflection's
    // coordinates and its constant color. The front face programs of the rigid ADD family turn
    // the mirrored direction itself and write the coordinates with a q of 1.
    if (second != NONE) {
        // The coordinates of the second strip before the reflection map.
        var uv: vec2<u32>;
        if (second_kind == 1u) {
            out[6] = highlight;
        } else if (second_kind == 3u) {
            // The second strip of a routine of the six-light program: the coordinates of the second
            // layer, those of the first layer moved by the emboss shift, or those of the mirrored
            // direction through the world matrix.
            if (emboss) {
                // e = (V0 L.x + V1 L.y) + V2 L.z, L light 0's direction times the emboss scale.
                let V = A[B + B_EMBOSS] + j * 9u;
                var l: vec3<u32>;
                for (var k = 0u; k < 3u; k = k + 1u) {
                    l[k] = x_mul(P[L + L_DIRECTION + k], P[M + M_EMBOSS]);
                }
                let st = vec2<u32>(p.w, t);
                for (var k = 0u; k < 2u; k = k + 1u) {
                    let e = x_add(x_add(x_mul(A[V + k], l.x), x_mul(A[V + 3u + k], l.y)), x_mul(A[V + 6u + k], l.z));
                    uv[k] = x_mul(x_add(x_add(st[k], P[M + M_SCROLL + k]), e), P[M + M_SECOND_SCALE + k]);
                }
                six_second = 0x80808080u;
            } else if (program == PROGRAM_SIX_STRIP) {
                let st = vec2<u32>(p.w, t);
                for (var k = 0u; k < 2u; k = k + 1u) {
                    uv[k] = x_mul(x_add(st[k], P[M + M_SECOND_SCROLL + k]), P[M + M_SECOND_SCALE + k]);
                }
            } else {
                for (var k = 0u; k < 2u; k = k + 1u) {
                    let e = dot3(mirrored, vec3<u32>(P[WM + k], P[WM + 3u + k], P[WM + 6u + k]));
                    uv[k] = x_mul(x_mul(x_add(e, ONE), HALF), P[M + M_SECOND_SCALE + k]);
                }
            }
            out[6] = six_second;
        } else {
            let d = select(in_lights, mirrored, front);
            let rotated = P[X + X_ROTATION] != 0u;
            let Q = X + X_REFLECTION_ROTATION;
            let window = X + X_REFLECTION_WINDOW;
            for (var k = 0u; k < 2u; k = k + 1u) {
                var e = d[k];
                if (rotated) {
                    e = dot3(vec3<u32>(P[Q + k], P[Q + 4u + k], P[Q + 8u + k]), d);
                }
                uv[k] = x_add(x_mul(x_mul(x_add(e, ONE), HALF), P[window + 1u + 2u * k]), P[window + 2u * k]);
            }
            if (front) {
                out[3] = ONE;
            }
            out[6] = P[M + M_REFLECTION_COLOR];
        }
        if (second_kind != 1u) {
            let map = M + M_REFLECTION_MAP;
            for (var k = 0u; k < 2u; k = k + 1u) {
                out[4u + k] = x_add(x_mul(uv[k], P[map + 2u * k]), P[map + 2u * k + 1u]);
            }
        }
        put_vertex(P[H_VERTICES] + second + i, out);
        put_surface(P[H_VERTICES] + second + i, motion, world, normal, base, id);
    }
}
