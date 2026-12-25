// The contact shadows (zr_contact.cpp): the small shadows of the key light that the shadow maps miss,
// where a caster touches or nearly touches what it stands on or against. A short ray goes from each
// surface toward the light over the picture's depth, and the share of the shadow it finds takes the
// place of the shadow map's where it is the larger. Each program is a section of this file, from the
// line that names it (four dashes, the word program and its name, in a comment) to the next such line,
// placed after the part before the first of them, which every program shares. The device draws each
// as an image pass (zr_gpu_image_pass): a full-screen triangle, the parameters at binding 0, a linear
// sampler at 1 and the inputs from binding 2 on.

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

// What the receivers' table says of a surface (contact_find): not a receiver of the frame's shadow, a
// receiver that the shadow darkens as a whole (the places with their painted light), and one that loses
// only the key light's share of its light (characters and objects lit by the scene's lights).
const KIND_NONE: u32 = 0u;
const KIND_WHOLE: u32 = 1u;
const KIND_SHARE: u32 = 2u;
// The entries of the table on each of its rows: two texels each, the key, then the object's number in
// the shadow map and the flags.
const TABLE_ROW: u32 = 1024u;

// Interleaved gradient noise (Jimenez 2014): 0 to 1, different from the neighbours' in every
// direction.
fn gradient_noise(p: vec2f) -> f32 {
    return fract(52.9829189 * fract(dot(floor(p), vec2f(0.06711056, 0.00583715))));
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

// The receiver of the item key (low word, high word) in the table of count entries, sorted by the key
// (high word first): its kind, its object's number in the shadow map, and 1 when it is a character's, an
// enemy's, a mech's or an object's surface, not the place's: lit by the scene's lights, or of an object
// (ZrDrawItem.owner not 0). A key of 0 is no surface.
fn contact_find(table: texture_2d<u32>, key: vec2u, count: u32) -> vec3u {
    if (all(key == vec2u(0u)) || count == 0u) {
        return vec3u(KIND_NONE, 0u, 0u);
    }
    var low = 0u;
    var high = count;
    while (low < high) {
        let middle = (low + high) / 2u;
        let at = vec2u((middle % TABLE_ROW) * 2u, middle / TABLE_ROW);
        let k = textureLoad(table, at, 0).rg;
        if (k.y < key.y || (k.y == key.y && k.x < key.x)) {
            low = middle + 1u;
        } else {
            high = middle;
        }
    }
    if (low >= count) {
        return vec3u(KIND_NONE, 0u, 0u);
    }
    let at = vec2u((low % TABLE_ROW) * 2u, low / TABLE_ROW);
    if (any(textureLoad(table, at, 0).rg != key)) {
        return vec3u(KIND_NONE, 0u, 0u);
    }
    let entry = textureLoad(table, at + vec2u(1u, 0u), 0).rg;
    // A surface blended over the picture (a see-through surface that writes depth) neither receives nor
    // casts.
    if ((entry.y & 4u) != 0u) {
        return vec3u(KIND_NONE, 0u, 0u);
    }
    // An object's surface: 1, or 2 when it casts no contact shadow (ZR_ITEM_NO_CONTACT_CAST, a character's).
    let object = select(1u, 2u, (entry.y & 8u) != 0u);
    return vec3u(select(KIND_WHOLE, KIND_SHARE, (entry.y & 1u) != 0u), entry.x, select(0u, object, (entry.y & 3u) != 0u));
}

// The packed 16-bit receiver word (ZR_GPU_OUTPUT_CONTACT): kind in bits 0..1, object class in
// bits 2..3 (0 place, 1 object casting contact shadow, 2 character / ZR_ITEM_NO_CONTACT_CAST),
// shadow map caster owner in bits 4..15. Matches contact_find's vec3u(kind, owner, object).
fn contact_unpack(word: u32) -> vec3u {
    let kind = word & 3u;
    let obj = (word >> 2u) & 3u;
    let owner = word >> 4u;
    return vec3u(kind, owner, obj);
}

// The distance of a pixel in a depth texture along the view, clamped to texture bounds.
fn depth_at_tex(depth_tex: texture_2d<f32>, t: vec2i) -> f32 {
    let size = vec2i(textureDimensions(depth_tex)) - vec2i(1);
    return view_distance(textureLoad(depth_tex, clamp(t, vec2i(0), size), 0).r, u.p[0].x, u.p[0].y);
}

// The point of the view at a position in pixels of the target and a distance: x right, y up, the camera
// looking along -z. centre: the view's centre; pixel: the size of a pixel at distance 1 along x and y.
fn view_point(t: vec2f, z: f32, centre: vec2f, pixel: vec2f) -> vec3f {
    return vec3f((t.x - centre.x) * pixel.x * z, -(t.y - centre.y) * pixel.y * z, -z);
}

// The position in pixels of the target of a point of the view in front of the camera.
fn view_pixel(v: vec3f, centre: vec2f, pixel: vec2f) -> vec2f {
    let z = max(-v.z, 1e-6);
    return vec2f(v.x / (pixel.x * z) + centre.x, -v.y / (pixel.y * z) + centre.y);
}

// ---- program contact_trace
// The contact shadow at half size: for the pixel at the top left of each 2 x 2 of the target, the share
// of the shadow along a ray from its surface toward the light. The ray steps across the picture with a
// jitter that is the same at every picture; a step finds an occluder where the depth there lies in front
// of the ray by more than the surface's own tolerance and less than the thickness assumed of a caster,
// and where that surface stands off the receiver's own plane. The nearest occluder gives the share, which
// fades toward the ray's end. Out: the share, the distance, and 1 for a surface of an object, 0 for one of
// the place, 2 for none.
// p[0]: k, c of the view's depth, the target's size.
// p[1]: the view's centre and the size of a pixel at distance 1 along x and y, in pixels of the target.
// p[2]: the direction toward the light in the view, the ray's length on the places in the world.
// p[3]: the ray's length on characters and objects, the thickness of a caster as a share of the length,
//   the steps, the longest ray in pixels of the target.
// p[4]: the region of the view in pixels of the target (x0, y0, x1, y1).
// p[5]: k of the view's depth as a magnitude (a step of the stored depth at distance z is z^2 / k), the
//   entries of the table, the cell step in pixels of the target (0 or <= 1.5 defaults to 2).
@group(0) @binding(2) var depth_full: texture_2d<f32>;
@group(0) @binding(3) var ids: texture_2d<u32>;
@group(0) @binding(4) var table: texture_2d<u32>;

fn depth_at(t: vec2i) -> f32 {
    let size = vec2i(textureDimensions(depth_full)) - vec2i(1);
    return view_distance(textureLoad(depth_full, clamp(t, vec2i(0), size), 0).r, u.p[0].x, u.p[0].y);
}

@fragment
fn contact_trace(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let size = vec2i(u.p[0].zw);
    let step = select(2, i32(u.p[5].z), u.p[5].z > 1.5);
    let at = min(q * step, size - vec2i(1));
    let z = depth_at(at);
    let t = vec2f(at) + 0.5;
    if (z <= 0.0 || t.x < u.p[4].x || t.y < u.p[4].y || t.x > u.p[4].z || t.y > u.p[4].w) {
        return vec4f(0.0, z, 2.0, 0.0);
    }
    let found = contact_find(table, textureLoad(ids, at, 0).rg, u32(u.p[5].y));
    if (found.x == KIND_NONE) {
        return vec4f(0.0, z, 2.0, 0.0);
    }
    let centre = u.p[1].xy;
    let pixel = u.p[1].zw;
    let p = view_point(t, z, centre, pixel);
    // The plane of the surface from the depth around it: on each axis the side nearer in depth.
    let zl = depth_at(at - vec2i(1, 0));
    let zr = depth_at(at + vec2i(1, 0));
    let zu = depth_at(at - vec2i(0, 1));
    let zd = depth_at(at + vec2i(0, 1));
    var dx = view_point(t + vec2f(1.0, 0.0), zr, centre, pixel) - p;
    if (zr <= 0.0 || (zl > 0.0 && abs(zl - z) < abs(zr - z))) {
        dx = p - view_point(t - vec2f(1.0, 0.0), zl, centre, pixel);
    }
    var dy = view_point(t + vec2f(0.0, 1.0), zd, centre, pixel) - p;
    if (zd <= 0.0 || (zu > 0.0 && abs(zu - z) < abs(zd - z))) {
        dy = p - view_point(t - vec2f(0.0, 1.0), zu, centre, pixel);
    }
    let raw_n = cross(dy, dx);
    let n2 = dot(raw_n, raw_n);
    if (!(n2 > 1e-20)) {
        return vec4f(0.0, z, f32(found.z), 0.0);
    }
    var n = raw_n * inverseSqrt(n2);
    if (dot(n, -p) < 0.0) {
        n = -n;
    }
    let light = u.p[2].xyz;
    // A surface turned away from the light is in its own shade: nothing to find.
    if (dot(n, light) <= 0.0) {
        return vec4f(0.0, z, f32(found.z), 0.0);
    }
    // The ray in the world, held to the longest on the screen.
    let object = found.z != 0u;
    var length_world = select(u.p[2].w, u.p[3].x, object);
    let end = view_pixel(p + light * length_world, centre, pixel);
    let on_screen = length(end - t);
    if (on_screen > u.p[3].w) {
        length_world = length_world * u.p[3].w / on_screen;
    }
    // On a character's or an object's own surface close to the camera, where the ray would reach
    // farther on the screen than half the longest, the shadow fades out, gone at the longest: the
    // shadow maps draw such a surface's shadows at their finest, and the creases of a face are not
    // the contacts these shadows are for. The places keep theirs at every distance.
    let near_fade = select(1.0, 1.0 - smoothstep(0.5, 1.0, on_screen / u.p[3].w), object);
    if (near_fade <= 0.0) {
        return vec4f(0.0, z, f32(found.z), 0.0);
    }
    let steps = u32(u.p[3].z);
    let thickness = length_world * u.p[3].y;
    let jitter = gradient_noise(vec2f(q));
    // The surface's own tolerance: the step of its depth across a pixel, two steps of the stored depth,
    // and a small share of the distance.
    let slope = max(abs(zr - zl), abs(zd - zu)) * 0.5;
    let depth_step = select(0.0, z * z / u.p[5].x, u.p[5].x > 0.0);
    let pixel_world = z * max(pixel.x, pixel.y);
    var shadow = 0.0;
    for (var i = 0u; i < steps; i = i + 1u) {
        // Denser near the surface, where the contacts are.
        let f = (f32(i) + jitter) / f32(steps);
        let s = f * f;
        let x = p + light * (length_world * s);
        let at_x = view_pixel(x, centre, pixel);
        if (at_x.x < u.p[4].x || at_x.y < u.p[4].y || at_x.x >= u.p[4].z || at_x.y >= u.p[4].w) {
            break;
        }
        let pixel_x = clamp(vec2i(floor(at_x)), vec2i(0), size - vec2i(1));
        if (all(pixel_x == at)) {
            continue;
        }
        let zs = depth_at(pixel_x);
        if (zs <= 0.0) {
            continue;
        }
        let zx = -x.z;
        let gap = zx - zs;
        let tolerance = slope * 1.5 + 2.0 * depth_step + 0.002 * zx;
        if (gap > tolerance && gap < thickness + tolerance) {
            // The surface found must stand off the receiver's plane: a sample of the receiver's own
            // surface, seen at a grazing angle, lies in that plane.
            let found_point = view_point(vec2f(pixel_x) + 0.5, zs, centre, pixel);
            if (dot(found_point - p, n) > pixel_world * 1.5 + tolerance) {
                // Only objects cast here: the places hold their own shadows in their paint, characters,
                // enemies and mechs cast in the shadow maps alone (ZR_ITEM_NO_CONTACT_CAST), and a place or
                // a character that hides the light ends the ray.
                let caster = contact_find(table, textureLoad(ids, pixel_x, 0).rg, u32(u.p[5].y));
                if (caster.z == 1u) {
                    shadow = 1.0 - smoothstep(0.5, 1.0, s);
                }
                break;
            }
        }
    }
    return vec4f(shadow * near_fade, z, f32(found.z), 0.0);
}

// ---- program contact_trace_packed
// Packed 16-bit R16Uint contact-id version of contact_trace: reads ZR_GPU_OUTPUT_CONTACT directly
// without a receiver table or binary search.
@group(0) @binding(2) var depth_full: texture_2d<f32>;
@group(0) @binding(3) var contact_ids: texture_2d<u32>;

@fragment
fn contact_trace_packed(in: ImageOut) -> @location(0) vec4f {
    let q = vec2i(in.position.xy);
    let size = vec2i(u.p[0].zw);
    let step = select(2, i32(u.p[5].z), u.p[5].z > 1.5);
    let at = min(q * step, size - vec2i(1));
    let z = depth_at_tex(depth_full, at);
    let t = vec2f(at) + 0.5;
    if (z <= 0.0 || t.x < u.p[4].x || t.y < u.p[4].y || t.x > u.p[4].z || t.y > u.p[4].w) {
        return vec4f(0.0, z, 2.0, 0.0);
    }
    let found = contact_unpack(textureLoad(contact_ids, at, 0).r);
    if (found.x == KIND_NONE) {
        return vec4f(0.0, z, 2.0, 0.0);
    }
    let centre = u.p[1].xy;
    let pixel = u.p[1].zw;
    let p = view_point(t, z, centre, pixel);
    // The plane of the surface from the depth around it: on each axis the side nearer in depth.
    let zl = depth_at_tex(depth_full, at - vec2i(1, 0));
    let zr = depth_at_tex(depth_full, at + vec2i(1, 0));
    let zu = depth_at_tex(depth_full, at - vec2i(0, 1));
    let zd = depth_at_tex(depth_full, at + vec2i(0, 1));
    var dx = view_point(t + vec2f(1.0, 0.0), zr, centre, pixel) - p;
    if (zr <= 0.0 || (zl > 0.0 && abs(zl - z) < abs(zr - z))) {
        dx = p - view_point(t - vec2f(1.0, 0.0), zl, centre, pixel);
    }
    var dy = view_point(t + vec2f(0.0, 1.0), zd, centre, pixel) - p;
    if (zd <= 0.0 || (zu > 0.0 && abs(zu - z) < abs(zd - z))) {
        dy = p - view_point(t - vec2f(0.0, 1.0), zu, centre, pixel);
    }
    let raw_n = cross(dy, dx);
    let n2 = dot(raw_n, raw_n);
    if (!(n2 > 1e-20)) {
        return vec4f(0.0, z, f32(found.z), 0.0);
    }
    var n = raw_n * inverseSqrt(n2);
    if (dot(n, -p) < 0.0) {
        n = -n;
    }
    let light = u.p[2].xyz;
    // A surface turned away from the light is in its own shade: nothing to find.
    if (dot(n, light) <= 0.0) {
        return vec4f(0.0, z, f32(found.z), 0.0);
    }
    // The ray in the world, held to the longest on the screen.
    let object = found.z != 0u;
    var length_world = select(u.p[2].w, u.p[3].x, object);
    let end = view_pixel(p + light * length_world, centre, pixel);
    let on_screen = length(end - t);
    if (on_screen > u.p[3].w) {
        length_world = length_world * u.p[3].w / on_screen;
    }
    // On a character's or an object's own surface close to the camera, where the ray would reach
    // farther on the screen than half the longest, the shadow fades out, gone at the longest: the
    // shadow maps draw such a surface's shadows at their finest, and the creases of a face are not
    // the contacts these shadows are for. The places keep theirs at every distance.
    let near_fade = select(1.0, 1.0 - smoothstep(0.5, 1.0, on_screen / u.p[3].w), object);
    if (near_fade <= 0.0) {
        return vec4f(0.0, z, f32(found.z), 0.0);
    }
    let steps = u32(u.p[3].z);
    let thickness = length_world * u.p[3].y;
    let jitter = gradient_noise(vec2f(q));
    // The surface's own tolerance: the step of its depth across a pixel, two steps of the stored depth,
    // and a small share of the distance.
    let slope = max(abs(zr - zl), abs(zd - zu)) * 0.5;
    let depth_step = select(0.0, z * z / u.p[5].x, u.p[5].x > 0.0);
    let pixel_world = z * max(pixel.x, pixel.y);
    var shadow = 0.0;
    for (var i = 0u; i < steps; i = i + 1u) {
        // Denser near the surface, where the contacts are.
        let f = (f32(i) + jitter) / f32(steps);
        let s = f * f;
        let x = p + light * (length_world * s);
        let at_x = view_pixel(x, centre, pixel);
        if (at_x.x < u.p[4].x || at_x.y < u.p[4].y || at_x.x >= u.p[4].z || at_x.y >= u.p[4].w) {
            break;
        }
        let pixel_x = clamp(vec2i(floor(at_x)), vec2i(0), size - vec2i(1));
        if (all(pixel_x == at)) {
            continue;
        }
        let zs = depth_at_tex(depth_full, pixel_x);
        if (zs <= 0.0) {
            continue;
        }
        let zx = -x.z;
        let gap = zx - zs;
        let tolerance = slope * 1.5 + 2.0 * depth_step + 0.002 * zx;
        if (gap > tolerance && gap < thickness + tolerance) {
            // The surface found must stand off the receiver's plane: a sample of the receiver's own
            // surface, seen at a grazing angle, lies in that plane.
            let found_point = view_point(vec2f(pixel_x) + 0.5, zs, centre, pixel);
            if (dot(found_point - p, n) > pixel_world * 1.5 + tolerance) {
                // Only objects cast here: the places hold their own shadows in their paint, characters,
                // enemies and mechs cast in the shadow maps alone (ZR_ITEM_NO_CONTACT_CAST), and a place or
                // a character that hides the light ends the ray.
                let caster = contact_unpack(textureLoad(contact_ids, pixel_x, 0).r);
                if (caster.z == 1u) {
                    shadow = 1.0 - smoothstep(0.5, 1.0, s);
                }
                break;
            }
        }
    }
    return vec4f(shadow * near_fade, z, f32(found.z), 0.0);
}

// ---- shared contact_shadow
// Shared shadow-map sampling, tent filtering, occlusion lookup and shading helpers used by
// contact_apply, contact_apply_packed and contact_apply_occlusion_packed (which bind group 1).

// Bilateral depth-aware lookup of the reduced occlusion factor (rgb) and picture brightness (a)
// from 4 pre-loaded 2 x 2 texels around the pixel at distance z.
fn occlusion_bilateral(occ_depth: texture_2d<f32>, coords: array<vec2i, 4>, factors: array<vec4f, 4>,
                       t: vec2f, z: f32) -> vec4f {
    let inv_sigma = 1.44269504 / (0.02 * z);
    var sum = vec4f(0.0);
    var weights = 0.0;
    var nearest = vec4f(1.0);
    var nearest_gap = 1e30;
    for (var i = 0; i < 4; i = i + 1) {
        let o = vec2i(i & 1, i >> 1);
        let d = textureLoad(occ_depth, coords[i], 0).g;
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
    return select(nearest, sum / weights, weights > 1e-4);
}

// The occlusion's factor (rgb) and picture brightness (a) at a pixel at distance z, from its
// reduced texels as occlusion_apply of picture.wgsl takes them.
fn occlusion_at_rgba(occ: texture_2d<f32>, occ_depth: texture_2d<f32>, depth_tex: texture_2d<f32>,
                     position: vec2f, z: f32) -> vec4f {
    let occ_dim = textureDimensions(occ);
    let depth_dim = textureDimensions(depth_tex);
    let size = vec2i(occ_dim) - vec2i(1);
    let cell = max(1.0, round(f32(depth_dim.y) / f32(occ_dim.y)));
    let h = position / cell - 0.5;
    let base = vec2i(floor(h));
    var coords: array<vec2i, 4>;
    var factors: array<vec4f, 4>;
    for (var i = 0; i < 4; i = i + 1) {
        let o = vec2i(i & 1, i >> 1);
        let c = clamp(base + o, vec2i(0), size);
        coords[i] = c;
        factors[i] = textureLoad(occ, c, 0);
    }
    return occlusion_bilateral(occ_depth, coords, factors, h - floor(h), z);
}

// The occlusion's factor at a pixel at distance z, from its reduced texels as occlusion_apply of
// picture.wgsl takes it.
fn occlusion_at(occ: texture_2d<f32>, occ_depth: texture_2d<f32>, depth_tex: texture_2d<f32>,
                position: vec2f, z: f32) -> vec3f {
    return occlusion_at_rgba(occ, occ_depth, depth_tex, position, z).rgb;
}

// The shadow map of the key light, as the lit draws read it (lighting.wgsl).
struct ShadowReceive {
    matrix: array<mat4x4f, 4>,
    texel: array<vec4f, 4>,
    direction: vec4f,
    view: vec4f,
    fade: vec4f,
    params: vec4f,
    floors: array<vec4f, 64>, // the ground of each casting object (ZrGpuShadowReceive.floors)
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
// The objects whose ground the parameters hold (ZR_GPU_SHADOW_FLOORS of zr_gpu.h).
const SHADOW_FLOORS: u32 = 256u;
const SHADOW_WEIGHTS = array<f32, 4>(0.368, 1.0, 1.0, 0.368);
const SHADOW_WEIGHT_TOTAL: f32 = 7.485696; // (0.368 + 1.0 + 1.0 + 0.368)^2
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

// shadow_tiles_read of lighting.wgsl.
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

// shadow_cover of lighting.wgsl: the share of the shadow map's shadow at the point p of a surface facing
// n, of an object owner (0 for none), 0 to 1.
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
        let margin = (1.5 * texel.w + 2.0) / size;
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
            let halo = 1.5 * texel.w * inv_size;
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
            let oy = (f32(j) - 1.5) * texel.w;
            for (var i = 0; i < 4; i = i + 1) {
                let at = base_at + vec2f((f32(i) - 1.5) * texel.w, oy);
                let corner = floor(at);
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

// The key light's share of the light of the light set at a surface facing n, per lane: its term times
// its color over the three lights' and the ambient, as key_share of lighting.wgsl takes it without the
// material's color.
fn contact_share(n: vec3f) -> vec3f {
    let w = vec3f(max(dot(n, u.p[6].xyz), 0.0), max(dot(n, u.p[7].xyz), 0.0), max(dot(n, u.p[8].xyz), 0.0));
    let all = (w.x * u.p[9].rgb + w.y * u.p[10].rgb) + w.z * u.p[11].rgb + u.p[12].rgb;
    let key = min(u32(u.p[13].x), 2u);
    let term = w[key] * u.p[9u + key].rgb;
    return select(vec3f(0.0), clamp(term / max(all, vec3f(1e-6)), vec3f(0.0), vec3f(1.0)), all > vec3f(0.0));
}

// The share of the contact shadow from the 3 x 3 reduced-size texels around h, weighted by a tent
// of 1.5 texels and depth proximity. Reads directly from factor_tex (hot in L1 after the 4-tap
// early-out) so no 9-element array occupies live registers across pixels without contact shadows.
fn contact_tent(factor_tex: texture_2d<f32>, centre_texel: vec2i, size: vec2i, h: vec2f, z: f32,
                step_f: f32) -> f32 {
    let inv_sigma = 1.44269504 / (0.02 * z);
    let sample_offset = vec2f(0.5 / step_f);
    var sum = 0.0;
    var weights = 0.0;
    var nearest = 0.0;
    var nearest_gap = 1e30;
    for (var y = -1; y <= 1; y = y + 1) {
        for (var x = -1; x <= 1; x = x + 1) {
            let c = clamp(centre_texel + vec2i(x, y), vec2i(0), size);
            let s = textureLoad(factor_tex, c, 0).rg;
            if (s.g <= 0.0) {
                continue;
            }
            // The texel's sample lies at the top left pixel of its step x step cell (contact_trace).
            let d = abs(vec2f(c) + sample_offset - h);
            let tent = max(1.5 - d.x, 0.0) * max(1.5 - d.y, 0.0);
            let gap = abs(s.g - z);
            let w = tent * exp2(-gap * inv_sigma);
            sum = sum + s.r * w;
            weights = weights + w;
            if (gap < nearest_gap) {
                nearest_gap = gap;
                nearest = s.r;
            }
        }
    }
    return clamp(select(nearest, sum / weights, weights > 1e-4) * u.p[0].z, 0.0, 1.0);
}

// Fast 4-tap bilinear check covering all 9 texels of the 3 x 3 neighborhood around centre_texel:
// since factor.r >= 0 everywhere, their sum is > 0 iff at least one of the 9 texels holds a shadow.
fn contact_any_shadow(factor_tex: texture_2d<f32>, centre_texel: vec2i) -> bool {
    let fdim = vec2f(textureDimensions(factor_tex));
    let inv_f = 1.0 / fdim;
    let c0 = clamp(vec2f(centre_texel), vec2f(0.5), fdim - vec2f(0.5)) * inv_f;
    let c1 = clamp(vec2f(centre_texel) + vec2f(1.0), vec2f(0.5), fdim - vec2f(0.5)) * inv_f;
    let s00 = textureSampleLevel(factor_tex, linear_clamp, vec2f(c0.x, c0.y), 0.0).r;
    let s10 = textureSampleLevel(factor_tex, linear_clamp, vec2f(c1.x, c0.y), 0.0).r;
    let s01 = textureSampleLevel(factor_tex, linear_clamp, vec2f(c0.x, c1.y), 0.0).r;
    let s11 = textureSampleLevel(factor_tex, linear_clamp, vec2f(c1.x, c1.y), 0.0).r;
    return (s00 + s10 + s01 + s11) > 0.0;
}

// The debug view of ZOHAR_CONTACT_VIEW: the receivers tinted by kind (green the places, blue
// characters and objects) and the contact shadow in red.
fn contact_debug_color(kind: u32, contact: f32) -> vec4f {
    let tint = select(select(vec3f(1.0), vec3f(0.85, 1.0, 0.85), kind == KIND_WHOLE), vec3f(0.85, 0.85, 1.0),
                      kind == KIND_SHARE);
    return vec4f(mix(tint, vec3f(1.0, 0.1, 0.1), contact), 1.0);
}

// Evaluates the contact shadow's RGB multiplier against the shadow map (returns vec3f(1.0) when
// the depth plane is degenerate so fused occlusion mode keeps its occlusion factor).
fn contact_shadow_rgb(depth_tex: texture_2d<f32>, p: vec2i, z: f32, contact: f32, found: vec3u) -> vec3f {
    // The point in the world and the plane of its surface from the depth around it.
    let centre = u.p[1].xy;
    let pixel = u.p[1].zw;
    let tc = vec2f(p) + 0.5;
    let v = view_point(tc, z, centre, pixel);
    let zl = depth_at_tex(depth_tex, p - vec2i(1, 0));
    let zr = depth_at_tex(depth_tex, p + vec2i(1, 0));
    let zu = depth_at_tex(depth_tex, p - vec2i(0, 1));
    let zd = depth_at_tex(depth_tex, p + vec2i(0, 1));
    var dx = view_point(tc + vec2f(1.0, 0.0), zr, centre, pixel) - v;
    if (zr <= 0.0 || (zl > 0.0 && abs(zl - z) < abs(zr - z))) {
        dx = v - view_point(tc - vec2f(1.0, 0.0), zl, centre, pixel);
    }
    var dy = view_point(tc + vec2f(0.0, 1.0), zd, centre, pixel) - v;
    if (zd <= 0.0 || (zu > 0.0 && abs(zu - z) < abs(zd - z))) {
        dy = v - view_point(tc - vec2f(0.0, 1.0), zu, centre, pixel);
    }
    let raw_nv = cross(dy, dx);
    let nv2 = dot(raw_nv, raw_nv);
    if (!(nv2 > 1e-20)) {
        return vec3f(1.0);
    }
    var nv = raw_nv * inverseSqrt(nv2);
    if (dot(nv, -v) < 0.0) {
        nv = -nv;
    }
    let c4 = vec4f(v, 1.0);
    let world = vec3f(dot(u.p[2], c4), dot(u.p[3], c4), dot(u.p[4], c4));
    let n = normalize(vec3f(dot(u.p[2].xyz, nv), dot(u.p[3].xyz, nv), dot(u.p[4].xyz, nv)));
    let darkness = u.p[5].w;
    let map = shadow_cover(world, n, found.y) * darkness;
    var share = vec3f(1.0);
    if (found.x == KIND_SHARE) {
        share = contact_share(n);
    }
    let both = max(contact * darkness, map);
    let rgb = (vec3f(1.0) - both * share) / max(vec3f(1.0) - map * share, vec3f(1e-3));
    return clamp(rgb, vec3f(0.0), vec3f(1.0));
}

// Evaluates the shadow-map overlap, optional occlusion floor, and dither for a contact-shadow pixel.
fn contact_shade_pixel(depth_tex: texture_2d<f32>, occ: texture_2d<f32>, occ_depth: texture_2d<f32>,
                       pos: vec2f, p: vec2i, z: f32, contact: f32, found: vec3u) -> vec4f {
    var rgb = contact_shadow_rgb(depth_tex, p, z, contact, found);
    if (all(rgb >= vec3f(1.0))) {
        discard;
    }
    if (u.p[13].z > 0.5) {
        let o = max(occlusion_at(occ, occ_depth, depth_tex, pos, z), vec3f(1e-3));
        rgb = min(vec3f(1.0), rgb / o);
    }
    if (all(rgb >= vec3f(1.0))) {
        discard;
    }
    if (u.p[0].w > 0.5) {
        // Noise of half a level of a mid grey either way.
        let noise = (gradient_noise(pos) - 0.5) / 255.0;
        rgb = clamp(rgb + vec3f(noise), vec3f(0.0), vec3f(1.0));
    }
    return vec4f(rgb, 1.0);
}

// ---- program contact_apply
// The factor of the picture at the target's size: the share of the contact shadow taken from the
// reduced-size texels around the pixel at its own depth (a filter of 3 x 3 texels), the shadow map's share at the same point, and the
// larger of the two in place of the shadow map's, so that a pixel already in the map's shadow is not
// darkened twice: (1 - max(c, m) d s) / (1 - m d s), with d the darkness of the shadows and s the key
// light's share of the surface's light (1 on the places), multiplied into the picture by the blend.
// p[0]: k, c of the view's depth, the strength, the dither (1 on).
// p[1]: the view's centre and the size of a pixel at distance 1, in pixels of the target.
// p[2] to p[4]: the rows of the matrix from the camera to the world.
// p[5]: the key light of the light set toward the light, in the world, the darkness of the shadows.
// p[6] to p[8]: the light set's three directions toward each light, in the world.
// p[9] to p[11]: their colors. p[12]: the ambient color, the entries of the table.
// p[13]: the key light (0 to 2), the debug view (1 on), the occlusion (1: it ran at the same point,
//   its factor and distances are bound), the trace cell step (0 or <= 1.5 defaults to 2).
// Where the occlusion darkened the pixel too, the darker of the two factors is kept: the picture,
// already multiplied by the occlusion's factor o, is multiplied by min(1, f / o) per lane.
@group(0) @binding(2) var factor: texture_2d<f32>;
@group(0) @binding(3) var target_depth: texture_2d<f32>;
@group(0) @binding(4) var target_ids: texture_2d<u32>;
@group(0) @binding(5) var receivers: texture_2d<u32>;
@group(0) @binding(6) var occlusion: texture_2d<f32>;
@group(0) @binding(7) var occlusion_depth: texture_2d<f32>;

@fragment
fn contact_apply(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    // 4-tap bilinear probe over the 3 x 3 reduced-size texels: where none holds a shadow, as on
    // most of the picture, discard without reading full-resolution depth or ids.
    let step_f = select(2.0, u.p[13].w, u.p[13].w > 1.5);
    let size = vec2i(textureDimensions(factor)) - vec2i(1);
    let h = in.position.xy / step_f;
    let centre_texel = vec2i(floor(h));
    if (u.p[13].y < 0.5 && !contact_any_shadow(factor, centre_texel)) {
        discard;
    }
    let z = depth_at_tex(target_depth, p);
    if (z <= 0.0) {
        discard;
    }
    let contact = contact_tent(factor, centre_texel, size, h, z, step_f);
    if (u.p[13].y > 0.5) {
        let kind = contact_find(receivers, textureLoad(target_ids, p, 0).rg, u32(u.p[12].w)).x;
        return contact_debug_color(kind, contact);
    }
    if (contact < 1.0 / 512.0) {
        discard;
    }
    let found = contact_find(receivers, textureLoad(target_ids, p, 0).rg, u32(u.p[12].w));
    if (found.x == KIND_NONE) {
        discard;
    }
    return contact_shade_pixel(target_depth, occlusion, occlusion_depth, in.position.xy, p, z, contact, found);
}

// ---- program contact_apply_packed
// Packed 16-bit R16Uint contact-id version of contact_apply: reads ZR_GPU_OUTPUT_CONTACT directly
// without a receiver table or binary search.
@group(0) @binding(2) var factor: texture_2d<f32>;
@group(0) @binding(3) var target_depth: texture_2d<f32>;
@group(0) @binding(4) var contact_ids: texture_2d<u32>;
@group(0) @binding(5) var occlusion: texture_2d<f32>;
@group(0) @binding(6) var occlusion_depth: texture_2d<f32>;

@fragment
fn contact_apply_packed(in: ImageOut) -> @location(0) vec4f {
    let p = vec2i(in.position.xy);
    // 4-tap bilinear probe over the 3 x 3 reduced-size texels: where none holds a shadow, as on
    // most of the picture, discard without reading full-resolution depth or contact ids.
    let step_f = select(2.0, u.p[13].w, u.p[13].w > 1.5);
    let size = vec2i(textureDimensions(factor)) - vec2i(1);
    let h = in.position.xy / step_f;
    let centre_texel = vec2i(floor(h));
    if (u.p[13].y < 0.5 && !contact_any_shadow(factor, centre_texel)) {
        discard;
    }
    let z = depth_at_tex(target_depth, p);
    if (z <= 0.0) {
        discard;
    }
    let contact = contact_tent(factor, centre_texel, size, h, z, step_f);
    if (u.p[13].y > 0.5) {
        let kind = contact_unpack(textureLoad(contact_ids, p, 0).r).x;
        return contact_debug_color(kind, contact);
    }
    if (contact < 1.0 / 512.0) {
        discard;
    }
    let found = contact_unpack(textureLoad(contact_ids, p, 0).r);
    if (found.x == KIND_NONE) {
        discard;
    }
    return contact_shade_pixel(target_depth, occlusion, occlusion_depth, in.position.xy, p, z, contact, found);
}
