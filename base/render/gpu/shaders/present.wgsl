// Presentation of the game target and the overlay. The area filter (area.wgsl) comes before this.

@group(0) @binding(0) var tex: texture_2d<f32>;
@group(0) @binding(1) var samp: sampler;

struct BlitOut {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
}

@vertex
fn vs_blit(@builtin(vertex_index) index: u32) -> BlitOut {
    // One triangle that covers the viewport.
    var out: BlitOut;
    let x = f32((index << 1u) & 2u);
    let y = f32(index & 2u);
    out.position = vec4f(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0);
    out.uv = vec2f(x, y);
    return out;
}

struct Blit {
    source_size: vec4f, // width, height of the game target
    dest: vec4f,        // width, height of the picture in the window, filter (2 = sharp, 3 = bicubic, 4 = lanczos), hardware srgb view (1 on)
    blend: vec4f,       // rows the mixed copy is moved up by, its share, the dither's levels, rows of one line
    hdr: vec4f,         // surface mode (0 = 8-bit, 1 = 10-bit RGB10A2, 2 = 16-bit linear scRGB), scRGB white scale
}

// Interleaved gradient noise (Jimenez 2014): a value from 0 to 1 for a pixel that differs from its
// neighbours' in every direction, so that noise of it below one level shows no pattern.
fn gradient_noise(p: vec2f) -> f32 {
    return fract(52.9829189 * fract(dot(floor(p), vec2f(0.06711056, 0.00583715))));
}

// Extended sRGB to linear light (IEC 61966-2-2 / scRGB): matches srgb_to_linear on [0, 1] and
// extends smoothly above 1.0 without clamping, preserving HDR headroom.
fn extended_srgb_to_linear(c: vec3f) -> vec3f {
    let a = abs(c);
    let lin = select(pow((a + vec3f(0.055)) / 1.055, vec3f(2.4)), a / 12.92, a <= vec3f(0.04045));
    return sign(c) * lin;
}

// Encodes the presented picture color for the swapchain format:
//   0: 8-bit UNORM (clamped [0, 1], dither / 255)
//   1: 10-bit RGB10A2 UNORM (clamped [0, 1], dither / 1023)
//   2: 16-bit float linear scRGB (extended sRGB -> linear scaled by paper_white / 80, no 8-bit dither)
fn encode_present(color: vec3f, pos: vec2f) -> vec3f {
    if (blit.hdr.x > 1.5) {
        return extended_srgb_to_linear(max(color, vec3f(0.0))) * blit.hdr.y;
    }
    var out = clamp(color, vec3f(0.0), vec3f(1.0));
    if (blit.blend.z > 0.0) {
        // The dither: less than one level of the window's picture, centred on 0, so that the mean
        // stays the picture's and a gradient that falls between two levels is not cut into bands.
        let levels = select(255.0, 1023.0, blit.hdr.x > 0.5);
        out = out + vec3f((gradient_noise(pos) - 0.5) * blit.blend.z / levels);
    }
    return out;
}
@group(1) @binding(1) var<uniform> blit: Blit;

// The point of the game target to sample, in its pixels, for a point of the picture. The sharp
// filter samples the picture as if it were first scaled by the whole factor k with nearest
// sampling and then the rest of the way linearly: inside each enlarged pixel the coordinate
// stays on the pixel's centre, and only across the one-pixel seam between two enlarged pixels
// it moves, so the linear sampler blends just there.
fn source_point(uv: vec2f) -> vec2f {
    let t = uv * blit.source_size.xy;
    if (blit.dest.z < 1.5 || blit.dest.z > 2.5) {
        return t;
    }
    let k = max(floor(blit.dest.xy / blit.source_size.xy), vec2f(1.0));
    let p = t * k - 0.5;
    let i0 = floor(p);
    let a = floor((i0 + 0.5) / k);
    let b = floor((i0 + 1.5) / k);
    return a + 0.5 + select(vec2f(0.0), p - i0, b > a);
}

fn present_mitchell_w(x_in: f32) -> f32 {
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

fn present_lanczos3_w(x_in: f32) -> f32 {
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

fn sample_present_bicubic(point: vec2f, size: vec2f) -> vec3f {
    let last = vec2i(size) - vec2i(1);
    let p = point - vec2f(0.5);
    let base = vec2i(floor(p));
    let f = p - vec2f(base);
    let wx = array<f32, 4>(
        present_mitchell_w(f.x + 1.0),
        present_mitchell_w(f.x),
        present_mitchell_w(f.x - 1.0),
        present_mitchell_w(f.x - 2.0),
    );
    let wy = array<f32, 4>(
        present_mitchell_w(f.y + 1.0),
        present_mitchell_w(f.y),
        present_mitchell_w(f.y - 1.0),
        present_mitchell_w(f.y - 2.0),
    );
    var sum = vec3f(0.0);
    var wsum = 0.0;
    for (var j = 0; j < 4; j = j + 1) {
        let py = clamp(base.y + j - 1, 0, last.y);
        var row = vec3f(0.0);
        var rw = 0.0;
        for (var i = 0; i < 4; i = i + 1) {
            let px = clamp(base.x + i - 1, 0, last.x);
            let c = max(textureLoad(tex, vec2i(px, py), 0).rgb, vec3f(0.0));
            row = row + c * wx[i];
            rw = rw + wx[i];
        }
        sum = sum + row * wy[j];
        wsum = wsum + rw * wy[j];
    }
    return max(sum / max(wsum, 1e-6), vec3f(0.0));
}

fn sample_present_lanczos3(point: vec2f, size: vec2f) -> vec3f {
    let last = vec2i(size) - vec2i(1);
    let p = point - vec2f(0.5);
    let base = vec2i(floor(p));
    let f = p - vec2f(base);
    let wx = array<f32, 6>(
        present_lanczos3_w(f.x + 2.0),
        present_lanczos3_w(f.x + 1.0),
        present_lanczos3_w(f.x),
        present_lanczos3_w(f.x - 1.0),
        present_lanczos3_w(f.x - 2.0),
        present_lanczos3_w(f.x - 3.0),
    );
    let wy = array<f32, 6>(
        present_lanczos3_w(f.y + 2.0),
        present_lanczos3_w(f.y + 1.0),
        present_lanczos3_w(f.y),
        present_lanczos3_w(f.y - 1.0),
        present_lanczos3_w(f.y - 2.0),
        present_lanczos3_w(f.y - 3.0),
    );
    var sum = vec3f(0.0);
    var wsum = 0.0;
    var lo = vec3f(1e9);
    var hi = vec3f(-1e9);
    for (var j = 0; j < 6; j = j + 1) {
        let py = clamp(base.y + j - 2, 0, last.y);
        var row = vec3f(0.0);
        var rw = 0.0;
        for (var i = 0; i < 6; i = i + 1) {
            let px = clamp(base.x + i - 2, 0, last.x);
            let c = max(textureLoad(tex, vec2i(px, py), 0).rgb, vec3f(0.0));
            row = row + c * wx[i];
            rw = rw + wx[i];
            if ((j == 2 || j == 3) && (i == 2 || i == 3)) {
                lo = min(lo, c);
                hi = max(hi, c);
            }
        }
        sum = sum + row * wy[j];
        wsum = wsum + rw * wy[j];
    }
    return clamp(sum / max(wsum, 1e-6), lo, hi);
}

// Extended-range linear area mean for scRGB HDR downscaling: averages texels in linear light via
// extended_srgb_to_linear without clamping above 1.0, returning linear RGB directly.
fn area_mean_hdr(t: texture_2d<f32>, lo: vec2f, hi: vec2f, first_black: f32) -> vec3f {
    let last = vec2i(textureDimensions(t)) - vec2i(1);
    let i0 = vec2i(floor(lo));
    let n = min(vec2i(ceil(hi)) - i0, vec2i(AREA_MAX_SPAN));
    var sum = vec3f(0.0);
    var total = 0.0;
    for (var y = 0; y < n.y; y++) {
        let py = i0.y + y;
        let wy = min(hi.y, f32(py + 1)) - max(lo.y, f32(py));
        if (wy <= 0.0) {
            continue;
        }
        var row = vec3f(0.0);
        var row_weight = 0.0;
        for (var x = 0; x < n.x; x++) {
            let px = i0.x + x;
            let wx = min(hi.x, f32(px + 1)) - max(lo.x, f32(px));
            if (wx <= 0.0) {
                continue;
            }
            let c = textureLoad(t, clamp(vec2i(px, py), vec2i(0), last), 0);
            row += extended_srgb_to_linear(max(c.rgb, vec3f(0.0))) * wx;
            row_weight += wx;
        }
        if (f32(py) < first_black) {
            sum += row * wy;
        }
        total += row_weight * wy;
    }
    return sum / max(total, 1e-9);
}

// The picture where it is larger than its place in the window on a side: along that side each
// window pixel takes the area mean of the game target's pixels under it (area.wgsl), along a side
// where it is enlarged the filter's own sampling, as a box one source pixel wide about the filter's
// point (which weighs the two nearest pixels as the linear filter does) or a box inside the nearest
// pixel. rows: how far the copy of the line blend is moved down, in source pixels.
fn area_blit(uv: vec2f, rows: f32) -> vec3f {
    let size = blit.source_size.xy;
    let ratio = size / blit.dest.xy;
    let centre = uv * size;
    let point = source_point(uv);
    let nearest = blit.dest.z < 0.5;
    let point_lo = select(point - vec2f(0.5), floor(point) + vec2f(0.25), nearest);
    let point_hi = select(point + vec2f(0.5), floor(point) + vec2f(0.75), nearest);
    let reduced = ratio > vec2f(1.0);
    let lo = select(point_lo, centre - ratio * 0.5, reduced) + vec2f(0.0, rows);
    let hi = select(point_hi, centre + ratio * 0.5, reduced) + vec2f(0.0, rows);
    if (blit.hdr.x > 1.5) {
        return area_mean_hdr(tex, lo, hi, size.y);
    }
    if (blit.dest.w > 0.5) {
        return area_mean_linear(tex, samp, lo, hi, size.y).rgb;
    }
    return area_mean(tex, lo, hi, size.y).rgb;
}

// The copy of the line blend is one copy while a line of the original picture is one row of the
// window. Where a line is several rows, the one copy would show as a second image that many rows
// away, so it is spread over the last line of its move: as many pieces as a line has rows in the
// window, four at most, whose mean is mixed in.
fn blend_pieces() -> i32 {
    let shown_rows = blit.blend.w / max(blit.source_size.y / blit.dest.y, 1.0);
    return i32(clamp(round(shown_rows), 1.0, 4.0));
}

// How far piece (1 to pieces) is moved, in source pixels: the last piece by the whole move.
fn blend_rows(piece: i32, pieces: i32) -> f32 {
    return blit.blend.x - blit.blend.w * f32(pieces - piece) / f32(pieces);
}

@fragment
fn fs_blit(in: BlitOut) -> @location(0) vec4f {
    let size = blit.source_size.xy;
    if (any(size > blit.dest.xy)) {
        var reduced = area_blit(in.uv, 0.0);
        if (blit.blend.x > 0.0) {
            let pieces = blend_pieces();
            var copy = vec3f(0.0);
            for (var piece = 1; piece <= pieces; piece++) {
                copy = copy + area_blit(in.uv, blend_rows(piece, pieces));
            }
            reduced = mix(reduced, copy / f32(pieces), blit.blend.y);
        }
        if (blit.hdr.x > 1.5) {
            return vec4f(reduced * blit.hdr.y, 1.0);
        }
        return vec4f(encode_present(reduced, in.position.xy), 1.0);
    }
    let one_to_one = all(size == blit.dest.xy);
    let point = select(source_point(in.uv), in.uv * size, one_to_one);
    var color: vec3f;
    if (one_to_one) {
        color = max(textureLoad(tex, clamp(vec2i(point), vec2i(0), vec2i(size) - vec2i(1)), 0).rgb, vec3f(0.0));
    } else if (blit.dest.z > 3.5) {
        color = sample_present_lanczos3(point, size);
    } else if (blit.dest.z > 2.5) {
        color = sample_present_bicubic(point, size);
    } else {
        color = max(textureSampleLevel(tex, samp, point / size, 0.0).rgb, vec3f(0.0));
    }
    if (blit.blend.x > 0.0) {
        // The copy moved up: this row shows the rows below it, and black past the last one.
        let pieces = blend_pieces();
        var copy = vec3f(0.0);
        for (var piece = 1; piece <= pieces; piece++) {
            let below = point + vec2f(0.0, blend_rows(piece, pieces));
            let inside = select(0.0, 1.0, below.y < size.y);
            copy = copy + max(textureSampleLevel(tex, samp, below / size, 0.0).rgb, vec3f(0.0)) * inside;
        }
        color = mix(color, copy / f32(pieces), blit.blend.y);
    }
    return vec4f(encode_present(color, in.position.xy), 1.0);
}

struct Ui {
    window_size: vec4f, // width, height, scRGB HDR active (1 on), scRGB white scale
}
@group(1) @binding(0) var<uniform> ui: Ui;

struct UiIn {
    @location(0) position: vec2f,
    @location(1) uv: vec2f,
    @location(2) color: vec4f,
}
struct UiOut {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) color: vec4f,
}

@vertex
fn vs_ui(in: UiIn) -> UiOut {
    var out: UiOut;
    out.position = vec4f(in.position.x / ui.window_size.x * 2.0 - 1.0, 1.0 - in.position.y / ui.window_size.y * 2.0, 0.0, 1.0);
    out.uv = in.uv;
    out.color = in.color;
    return out;
}

@fragment
fn fs_ui(in: UiOut) -> @location(0) vec4f {
    let c = in.color * textureSample(tex, samp, in.uv);
    if (ui.window_size.z > 0.5) {
        return vec4f(srgb_to_linear(c.rgb) * ui.window_size.w, c.a);
    }
    return c;
}
