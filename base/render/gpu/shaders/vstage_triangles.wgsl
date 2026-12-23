// The vertex stage of the scene renderer on the graphics card: the triangle pass.
//
// One invocation per vertex that the vertex pass wrote. The vertex that ends a triangle of its
// strip writes the triangle's three indices, or three times its own index (a degenerate
// triangle, which draws nothing) when the triangle is dropped: one of its three vertices is
// outside the clip volume, the face test of a pass that draws one side rejects it, its last
// vertex lies beyond the item's planes (bit 1 of its flag word, counted with the face test), or
// one of its vertices was kept beyond the original's clip volume (bit 3) and the triangle does
// not lie flat in the world (counted with the face test too) (stage_face_test, stage_plane_drop,
// stage_ground_guard and stage_assemble of zr_scene.cpp). The face test takes the stored face
// normal of the vertex, or the cross product of the last three positions after the shape blend
// and the joints (written by the vertex pass), with the sign alternating along the strip, and
// dots it with the direction to the camera as (x + z) + y. The runs lie one after another, so
// the triangles of run r start 2 (r + 1) places before the index of their last vertex. The kept
// triangles keep the order of the processor's list.
//
// Each decision is counted for the run's item: kept, dropped by the clip rule, dropped by the
// face test, the counters of stage_assemble.
//
// The x_ operations come from the same set as the vertex pass's, placed before this text.

@group(0) @binding(0) var<storage, read> P: array<u32>;
@group(0) @binding(1) var<storage, read> A: array<u32>;
@group(0) @binding(2) var<storage, read> F: array<u32>;
@group(0) @binding(3) var<storage, read> W: array<u32>;
@group(0) @binding(4) var<storage, read_write> I: array<u32>;
@group(0) @binding(5) var<storage, read_write> C: array<atomic<u32>>;

const H_VIEWS: u32 = 0u;
const H_ITEMS: u32 = 1u;
const H_RUNS: u32 = 2u;
const H_VERTICES: u32 = 5u;
const H_LIGHTS: u32 = 9u;
const H_FLAGS: u32 = 15u;
const FLAG_COUNT_TRIANGLES: u32 = 2u;
const VIEW_WORDS: u32 = 12u;
const V_CAMERA: u32 = 8u;
const ITEM_WORDS: u32 = 56u;
const I_CLIP: u32 = 0u;
const I_VIEW: u32 = 16u;
const I_FLAGS: u32 = 17u;
const I_LIGHT: u32 = 28u;
const I_WORLD: u32 = 32u; // rows 0 to 3 of the world matrix, 3 words each
const FLAG_CAMERA_VALID: u32 = 0x80000000u;
const LIGHT_WORDS: u32 = 92u;
const L_CAMERA: u32 = 28u;
const B_FACE_NORMALS: u32 = 5u;
const RUN_WORDS: u32 = 8u;
const R_ITEM: u32 = 0u;
const R_FIRST: u32 = 2u;
const R_BLOCK: u32 = 3u;
const R_LOCAL: u32 = 4u;
const R_MODES: u32 = 6u; // bits 0 and 1: 0 no face test, 1 the stored face normals, 2 from the positions, bit 4: keep_beyond, bit 5: keep_sloped
const ZERO: u32 = 0u;
const ONE: u32 = 0x3f800000u;
const FOUR: u32 = 0x40800000u;
const MIN_SLOPE_DIST2: u32 = 0x3d800000u; // 0.0625 = 0.25^2
// Trivial frustum rejection outcode bits (w <= 0, x < -4w, x > 4w, y < -w, y > w).
const FRUSTUM_MASK: u32 = 128u | 256u | 512u | 1024u | 2048u;

fn position(v: u32) -> vec3<u32> {
    return vec3<u32>(W[v * 3u], W[v * 3u + 1u], W[v * 3u + 2u]);
}

// stage_face_test for the triangle that ends at vertex v, the i-th of its run: true when the
// pass does not draw it.
fn face_skip(R: u32, item: u32, mode: u32, v: u32, i: u32) -> bool {
    var normal: vec3<u32>;
    let p2 = position(v);
    if (mode == 2u) {
        let p0 = position(v - 2u);
        let p1 = position(v - 1u);
        let a = vec3<u32>(x_sub(p1.x, p0.x), x_sub(p1.y, p0.y), x_sub(p1.z, p0.z));
        let b = vec3<u32>(x_sub(p2.x, p0.x), x_sub(p2.y, p0.y), x_sub(p2.z, p0.z));
        let sign = select(0xbf800000u, ONE, (i & 1u) != 0u);
        normal.x = x_mul(sign, x_sub(x_mul(a.y, b.z), x_mul(a.z, b.y)));
        normal.y = x_mul(sign, x_sub(x_mul(a.z, b.x), x_mul(a.x, b.z)));
        normal.z = x_mul(sign, x_sub(x_mul(a.x, b.y), x_mul(a.y, b.x)));
    } else {
        let B = P[R + R_BLOCK];
        let fo = A[B + B_FACE_NORMALS] + (P[R + R_LOCAL] + i) * 3u;
        normal = vec3<u32>(A[fo], A[fo + 1u], A[fo + 2u]);
    }
    let c = P[H_LIGHTS] + P[item + I_LIGHT] * LIGHT_WORDS + L_CAMERA;
    let t = vec3<u32>(x_sub(P[c], p2.x), x_sub(P[c + 1u], p2.y), x_sub(P[c + 2u], p2.z));
    let product = x_add(x_add(x_mul(normal.x, t.x), x_mul(normal.z, t.z)), x_mul(normal.y, t.y));
    let front = x_lt(product, ZERO);
    let front_pass = ((P[item + I_FLAGS] >> 2u) & 3u) == 1u;
    return select(front, !front, front_pass);
}

// stage_ground_guard for the triangle that ends at vertex v (the i-th of its run): true when a
// beyond triangle should be dropped. Kept when (a) keep_sloped and non-vertical (world.x^2 +
// world.z^2 <= 4 * world.y^2), (b) flat in the world (unless it has a vertex with w <= 0 and
// fails the upward ground clearance check: downward-facing, wholly above camera Y, behind/on
// the plane, or rising above camera Y within 0.25 units of the camera), or (c) all 3 vertices
// lie strictly on one side and either all 3 are only horizontally outside the clip volume or
// its camera-space geometric normal faces sideways.
fn ground_skip(item: u32, v: u32, i: u32, all_flags: u32, any_flags: u32, keep_sloped: bool) -> bool {
    if ((all_flags & 16u) != 0u && (all_flags & (32u | 64u)) != 0u) {
        return false;
    }
    let p0 = position(v - 2u);
    let p1 = position(v - 1u);
    let p2 = position(v);
    let a = vec3<u32>(x_sub(p1.x, p0.x), x_sub(p1.y, p0.y), x_sub(p1.z, p0.z));
    let b = vec3<u32>(x_sub(p2.x, p0.x), x_sub(p2.y, p0.y), x_sub(p2.z, p0.z));
    let n = vec3<u32>(x_sub(x_mul(a.y, b.z), x_mul(a.z, b.y)), x_sub(x_mul(a.z, b.x), x_mul(a.x, b.z)),
                      x_sub(x_mul(a.x, b.y), x_mul(a.y, b.x)));
    let WM = item + I_WORLD;
    var world: vec3<u32>;
    for (var c = 0u; c < 3u; c = c + 1u) {
        world[c] = x_add(x_add(x_mul(n.x, P[WM + c]), x_mul(n.y, P[WM + 3u + c])), x_mul(n.z, P[WM + 6u + c]));
    }
    let horiz2 = x_add(x_mul(world.x, world.x), x_mul(world.z, world.z));
    let vert2 = x_mul(world.y, world.y);
    if (keep_sloped && x_le(horiz2, x_mul(FOUR, vert2))) {
        return false;
    }
    if (x_le(horiz2, vert2)) {
        if ((any_flags & 128u) == 0u || (P[item + I_FLAGS] & FLAG_CAMERA_VALID) == 0u) {
            return false;
        }
        let downward = select(x_lt(world.y, ZERO), x_gt(world.y, ZERO), (i & 1u) != 0u);
        if (!downward) {
            let view = P[H_VIEWS] + P[item + I_VIEW] * VIEW_WORDS;
            let cam_x = P[view + V_CAMERA];
            let cam_y = P[view + V_CAMERA + 1u];
            let cam_z = P[view + V_CAMERA + 2u];
            let wy0 = x_add(x_add(x_add(x_mul(p0.x, P[WM + 1u]), x_mul(p0.y, P[WM + 4u])), x_mul(p0.z, P[WM + 7u])), P[WM + 10u]);
            let wy1 = x_add(x_add(x_add(x_mul(p1.x, P[WM + 1u]), x_mul(p1.y, P[WM + 4u])), x_mul(p1.z, P[WM + 7u])), P[WM + 10u]);
            let wy2 = x_add(x_add(x_add(x_mul(p2.x, P[WM + 1u]), x_mul(p2.y, P[WM + 4u])), x_mul(p2.z, P[WM + 7u])), P[WM + 10u]);
            let above = x_gt(wy0, cam_y) && x_gt(wy1, cam_y) && x_gt(wy2, cam_y);
            if (!above) {
                let wx0 = x_add(x_add(x_add(x_mul(p0.x, P[WM]), x_mul(p0.y, P[WM + 3u])), x_mul(p0.z, P[WM + 6u])), P[WM + 9u]);
                let wz0 = x_add(x_add(x_add(x_mul(p0.x, P[WM + 2u]), x_mul(p0.y, P[WM + 5u])), x_mul(p0.z, P[WM + 8u])), P[WM + 11u]);
                let sign = select(ONE, 0xbf800000u, (i & 1u) != 0u);
                let ox = x_mul(sign, world.x);
                let oy = x_mul(sign, world.y);
                let oz = x_mul(sign, world.z);
                let dot = x_add(x_add(x_mul(x_sub(cam_x, wx0), ox), x_mul(x_sub(cam_y, wy0), oy)), x_mul(x_sub(cam_z, wz0), oz));
                let below_all = x_le(wy0, cam_y) && x_le(wy1, cam_y) && x_le(wy2, cam_y);
                let len2 = x_add(horiz2, vert2);
                if (x_gt(dot, ZERO) && (below_all || x_le(x_mul(MIN_SLOPE_DIST2, len2), x_mul(dot, dot)))) {
                    return false;
                }
            }
        }
    }
    if ((all_flags & (32u | 64u)) != 0u) {
        let CM = item + I_CLIP;
        let m0 = P[CM];
        let m4 = P[CM + 4u];
        let m8 = P[CM + 8u];
        let m3 = P[CM + 3u];
        let m7 = P[CM + 7u];
        let m11 = P[CM + 11u];
        let lx2 = x_add(x_add(x_mul(m0, m0), x_mul(m4, m4)), x_mul(m8, m8));
        let lz2 = x_add(x_add(x_mul(m3, m3), x_mul(m7, m7)), x_mul(m11, m11));
        let nx = x_add(x_add(x_mul(n.x, m0), x_mul(n.y, m4)), x_mul(n.z, m8));
        let nz = x_add(x_add(x_mul(n.x, m3), x_mul(n.y, m7)), x_mul(n.z, m11));
        if (x_gt(x_mul(x_mul(nx, nx), lz2), x_mul(x_mul(nz, nz), lx2))) {
            return false;
        }
    }
    return true;
}

@compute @workgroup_size(64)
fn triangle_pass(@builtin(global_invocation_id) gid: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let v = gid.x + gid.y * groups.x * 64u;
    if (v >= P[H_VERTICES]) {
        return;
    }
    let f = F[v];
    if ((f & 4u) == 0u) {
        return;
    }
    let run = f >> 12u;
    let t = v - 2u * (run + 1u);
    let R = P[H_RUNS] + run * RUN_WORDS;
    let item_index = P[R + R_ITEM];
    let f1 = F[v - 1u];
    let f0 = F[v - 2u];
    // 0 kept, 1 dropped by the clip rule, 2 dropped by the face test.
    var decision = 0u;
    if (((f | f1 | f0) & 1u) != 0u || ((f & f1 & f0) & FRUSTUM_MASK) != 0u) {
        decision = 1u;
    } else {
        let mode = P[R + R_MODES] & 3u;
        let item = P[H_ITEMS] + item_index * ITEM_WORDS;
        if ((f & 2u) != 0u) {
            decision = 2u;
        } else if (mode != 0u && face_skip(R, item, mode, v, v - P[R + R_FIRST])) {
            decision = 2u;
        } else if ((P[R + R_MODES] & 16u) == 0u && ((f | f1 | f0) & 8u) != 0u &&
                   ground_skip(item, v, v - P[R + R_FIRST], f & f1 & f0, f | f1 | f0, (P[R + R_MODES] & 32u) != 0u)) {
            decision = 2u;
        }
    }
    let dropped = decision != 0u;
    I[t * 3u] = select(v - 2u, v, dropped);
    I[t * 3u + 1u] = select(v - 1u, v, dropped);
    I[t * 3u + 2u] = v;
    if ((P[H_FLAGS] & FLAG_COUNT_TRIANGLES) != 0u) {
        atomicAdd(&C[item_index * 3u + decision], 1u);
    }
}
