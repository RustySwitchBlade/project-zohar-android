/* The 2D drawing of the menus and windows on the render services (x3_ui2d.h). */
#include "x3_ui2d.h"

#include "x3_balloon.h"
#include "x3_draw.h"
#include "x3_frame.h"
#include "x3_page.h"
#include "zohar/zlog.h"

#include <string.h>

/* The state the drawers set, as the original's register writes left it for the draws after them. */
static struct {
    ZrState state;       /* blend, tests, depth write, scissor, filter */
    unsigned int base;   /* texture place: base and palette in blocks, buffer width, format */
    unsigned int width;
    unsigned int format;
    unsigned int palette;
    int texture_alpha;
    int texture_function;
    int clamp[2];        /* per axis 0 repeat, 1 clamp, 2 and 3 a region */
    int region[4];       /* u min, u max, v min, v max of a region */
    unsigned int page;   /* the page drawn into, as the original named it */
    int page_known;      /* 0 before the first x3_ui2d_target: the frame */
    uint32_t page_drawn; /* x3_frame_drawn() when x3_ui2d_target set ui.page */
    uint32_t color;
    int ready;
} ui;

static int ui_log(void) {
    return zlog_channel("x3.ui2d");
}

static void ui_init(void) {
    if (ui.ready) {
        return;
    }
    x3_draw_state(&ui.state);
    x3_draw_blend(&ui.state, 0, 1, 0, 1, 0);
    ui.state.depth_write = 0;
    ui.clamp[0] = ui.clamp[1] = 1;
    ui.color = 0x80808080u;
    ui.ready = 1;
}

void x3_ui2d_blend(int a, int b, int c, int d, int fix) {
    ui_init();
    x3_draw_blend(&ui.state, a, b, c, d, fix);
}

void x3_ui2d_test(int alpha_on, int alpha_method, int alpha_ref, int alpha_fail, int dest_on, int dest_mode,
                  int depth_on, int depth_method) {
    ui_init();
    x3_draw_test(&ui.state, alpha_on, alpha_method, alpha_ref, alpha_fail, dest_on, dest_mode, depth_on, depth_method);
}

void x3_ui2d_depth_write(int on) {
    ui_init();
    x3_draw_depth_write(&ui.state, on);
}

void x3_ui2d_scissor(int x0, int y0, int x1, int y1) {
    ui_init();
    ui.state.scissor_enable = 0;
    if (x0 <= 0 && y0 <= 0 && x1 >= ZR_GAME_WIDTH - 1 && y1 >= ZR_GAME_HEIGHT - 1) {
        return;
    }
    x3_draw_scissor(&ui.state, x0, x1, y0, y1);
    if (!ui.state.scissor_enable) {
        /* An empty rectangle: nothing is drawn until the next scissor. */
        ui.state.scissor_enable = 1;
        ui.state.scissor[0] = 0;
        ui.state.scissor[1] = 0;
        ui.state.scissor[2] = 0;
        ui.state.scissor[3] = 0;
    }
}

int x3_ui2d_get_scissor(int *x0, int *y0, int *x1, int *y1) {
    ui_init();
    if (!ui.state.scissor_enable) {
        return 0;
    }
    *x0 = ui.state.scissor[0];
    *y0 = ui.state.scissor[1];
    *x1 = ui.state.scissor[0] + ui.state.scissor[2];
    *y1 = ui.state.scissor[1] + ui.state.scissor[3];
    return 1;
}

void x3_ui2d_texture(unsigned int base_block, unsigned int buffer_width, unsigned int pixel_format,
                     unsigned int palette_block, int texture_alpha, int texture_function) {
    ui_init();
    ui.base = base_block;
    ui.width = buffer_width;
    ui.format = pixel_format;
    ui.palette = palette_block;
    ui.texture_alpha = texture_alpha;
    ui.texture_function = texture_function;
}

void x3_ui2d_palette(unsigned int palette_block) {
    ui_init();
    ui.palette = palette_block;
}

void x3_ui2d_filter(int linear) {
    ui_init();
    x3_draw_filter(&ui.state, linear);
}

void x3_ui2d_clamp(int u_mode, int v_mode, int u_min, int u_max, int v_min, int v_max) {
    ui_init();
    ui.clamp[0] = u_mode;
    ui.clamp[1] = v_mode;
    ui.region[0] = u_min;
    ui.region[1] = u_max;
    ui.region[2] = v_min;
    ui.region[3] = v_max;
}

void x3_ui2d_target(unsigned int page) {
    ui_init();
    ui.page = page;
    ui.page_known = 1;
    ui.page_drawn = x3_frame_drawn();
}

void x3_ui2d_color(uint32_t rgba) {
    ui_init();
    ui.color = rgba;
}

uint32_t x3_ui2d_current_color(void) {
    ui_init();
    return ui.color;
}

/* Makes the page of the state the target. Returns the page (>= 0) on success, or -1 when the draws are left out. */
static int ui_target(void) {
    int page = X3_PAGE_FRAME;

    if (ui.page_known && ui.page_drawn != x3_frame_drawn()) {
        ui.page_known = 0;
    }
    if (x3_frame_current() == 0) {
        return -1;
    }
    if (ui.page_known) {
        page = x3_pageOfBase(ui.page);
        if (page < 0) {
            static int reported;

            if (!reported) {
                reported = 1;
                zlog_write(ui_log(), ZLOG_WARN, "a 2D draw goes into page %u, which the port does not keep", ui.page);
            }
            return -1;
        }
    }
    return x3_pageTarget(page) ? page : -1;
}

/* The texture of the state: an uploaded picture at its place, or else a page of the picture read through its capture.
 * 0 when there is none (the draw is left out). */
static int ui_texture(ZrState *state, int *width, int *height) {
    int page;
    int slot;

    if (x3_draw_texture(state, ui.base, ui.width, ui.format, ui.palette, ui.texture_alpha, ui.texture_function, width,
                        height)) {
        return 1;
    }
    if ((ui.base & 31) != 0) {
        return 0;
    }
    page = x3_pageOfBase(ui.base >> 5);
    slot = page >= 0 ? x3_pageTexture(page) : -1;
    if (slot < 0) {
        return 0;
    }
    state->texture.kind = ZR_TEXTURE_CAPTURE;
    state->texture.slot = (uint8_t)slot;
    state->texture.image = 0;
    state->texture_alpha = ui.texture_alpha != 0 && ui.format != 1;
    state->texture_function = (uint8_t)(ui.texture_function & 3);
    *width = x3_pageTexelWidth(ui.base >> 5);
    *height = 448;
    return 1;
}

/* The vertices of the original's register values: the drawing origin is taken away. */
static void ui_vertex(X3DrawVertex *out, const X3DrawVertex *in) {
    *out = *in;
    out->x = X3_DRAW_X(in->x);
    out->y = X3_DRAW_Y(in->y);
    out->z = in->z & 0xFFFFFFu;
}

#define UI_BATCH 96

/* Draws the vertices with a state whose texture is set (or none): batches and flat shading. */
static void ui_draw(ZrState *state, int kind, int flags, const X3DrawVertex *vertices, int count, int width,
                    int height) {
    X3DrawVertex batch[UI_BATCH];
    int i;

    if (!(flags & X3_UI2D_BLEND)) {
        state->blend = ZR_BLEND_NONE;
    }
    if (flags & X3_UI2D_AREA_SCALED) {
        state->area_scaled = 1;
    }
    if (kind == X3_DRAW_SPRITES || kind == X3_DRAW_POINTS || (flags & X3_UI2D_GOURAUD)) {
        /* A sprite takes its second corner's colour, as x3_draw_primitives draws it. */
        int done = 0;

        while (done < count) {
            int part = count - done;

            if (part > UI_BATCH) {
                part = UI_BATCH;
                if (kind == X3_DRAW_SPRITES || kind == X3_DRAW_LINES) {
                    part &= ~1;
                } else if (kind == X3_DRAW_TRIANGLES) {
                    part -= part % 3;
                }
            }
            for (i = 0; i < part; i++) {
                ui_vertex(&batch[i], &vertices[done + i]);
            }
            x3_draw_primitives(state, kind, batch, part, width, height);
            if (kind == X3_DRAW_TRIANGLE_STRIP || kind == X3_DRAW_TRIANGLE_FAN || kind == X3_DRAW_LINE_STRIP) {
                if (part < count - done) {
                    /* Strips and fans longer than a batch: the original's queue never held one. */
                    static int reported;

                    if (!reported) {
                        reported = 1;
                        zlog_write(ui_log(), ZLOG_WARN, "a 2D strip of %d vertices is cut", count);
                    }
                }
                break;
            }
            done += part;
        }
        return;
    }
    /* Flat shading: each triangle or line takes the colour of its last vertex. */
    if (kind == X3_DRAW_LINES || kind == X3_DRAW_LINE_STRIP) {
        for (i = 0; i + 1 < count; i += kind == X3_DRAW_LINES ? 2 : 1) {
            ui_vertex(&batch[0], &vertices[i]);
            ui_vertex(&batch[1], &vertices[i + 1]);
            batch[0].rgba = batch[1].rgba;
            x3_draw_primitives(state, X3_DRAW_LINES, batch, 2, width, height);
        }
        return;
    }
    {
        int used = 0;

        for (i = 0; i + 2 < count; i += kind == X3_DRAW_TRIANGLES ? 3 : 1) {
            const X3DrawVertex *a = &vertices[kind == X3_DRAW_TRIANGLE_FAN ? 0 : i];

            ui_vertex(&batch[used], a);
            ui_vertex(&batch[used + 1], &vertices[i + 1]);
            ui_vertex(&batch[used + 2], &vertices[i + 2]);
            batch[used].rgba = batch[used + 1].rgba = batch[used + 2].rgba;
            used += 3;
            if (used + 3 > UI_BATCH) {
                x3_draw_primitives(state, X3_DRAW_TRIANGLES, batch, used, width, height);
                used = 0;
            }
        }
        if (used) {
            x3_draw_primitives(state, X3_DRAW_TRIANGLES, batch, used, width, height);
        }
    }
}

/* The state of a draw: the target made current, the anchor of the element. 0 when nothing is drawn. */
static int ui_begin(ZrState *state, int *out_page) {
    int page;

    ui_init();
    page = ui_target();
    if (page < 0) {
        return 0;
    }
    if (out_page != 0) {
        *out_page = page;
    }
    *state = ui.state;
    /* PORT: offscreen pages (e.g. X3_PAGE_WORK used by the skill board cell atlas and menu shard field)
     * span the wide frame width and are sampled in original 512x448 texel coordinates (x3_pageTexelWidth),
     * so draws into them use ZR_ANCHOR_FILL just like x3_page.c. Main-frame draws take the applied anchor
     * (x3_frame_anchor_applied) so per-record x3_frame_anchor_apply overrides during x3_xglFontFlush are not
     * overwritten by the caller's outer x3_frame_anchor(). */
    state->anchor = (uint8_t)(page != X3_PAGE_FRAME ? ZR_ANCHOR_FILL : x3_frame_anchor_applied());
    state->texture.kind = ZR_TEXTURE_NONE;
    state->texture.image = 0;
    /* PORT: the render services clamp a texture at the edges of the whole picture. The original's region clamp (an
     * atlas cell) only changes what a sample just beside the cell reads, at the edge of a sprite drawn with the
     * linear filter. */
    state->clamp_u = ui.clamp[0] != 0;
    state->clamp_v = ui.clamp[1] != 0;
    return 1;
}

void x3_ui2d_draw(int kind, int flags, const X3DrawVertex *vertices, int count) {
    ZrState state;
    int page = X3_PAGE_FRAME;
    int width = 0;
    int height = 0;
    int interface_layer;

    if (count <= 0 || !ui_begin(&state, &page)) {
        return;
    }
    if ((flags & X3_UI2D_TEXTURED) && !ui_texture(&state, &width, &height)) {
        return;
    }
    /* Menu, HUD and dialogue primitives into the main game target belong to the interface layer so
     * post-processing (tone mapping, DOF, lens flare) runs before them. Leave
     * offscreen pages, the balloon aux work target and unblended/untextured fullscreen clears
     * (x3_fontQueueSpriteReset / x3_fontQueueSpriteBlack) in the caller's layer. */
    interface_layer =
        page == X3_PAGE_FRAME && !x3_balloonWorkIsOpen() && (flags & (X3_UI2D_BLEND | X3_UI2D_TEXTURED)) != 0;
    if (interface_layer) {
        x3_frame_layer_begin(ZR_LAYER_INTERFACE);
    }
    ui_draw(&state, kind, flags, vertices, count, width, height);
    if (interface_layer) {
        x3_frame_layer_end();
    }
}

void x3_ui2d_draw_image(ZrImage *image, int width, int height, int kind, int flags, const X3DrawVertex *vertices,
                        int count) {
    ZrState state;

    if (count <= 0 || image == 0 || !ui_begin(&state, 0)) {
        return;
    }
    state.texture.kind = ZR_TEXTURE_IMAGE;
    state.texture.image = image;
    state.texture_alpha = 1;
    state.texture_function = 0;
    ui_draw(&state, kind, flags | X3_UI2D_TEXTURED, vertices, count, width, height);
}
