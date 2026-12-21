#ifndef FASTC_SW_RENDER_H
#define FASTC_SW_RENDER_H

/*
 * Pure-CPU XRGB software rasterizer shared by Linux (XImage) and Win32 (GDI DIB).
 *
 * Uses only base.h, draw_stream.h, and <math.h> (zero OS/X11/Win32/libc heap deps).
 * Pixels are packed 0xAARRGGBB (always opaque 0xFF alpha on write).
 */

#include "base.h"
#include "draw_stream.h"
#include <math.h>

typedef struct {
    u32 *pixels;
    i32  w;
    i32  h;
    i32  clip_x0;
    i32  clip_y0;
    i32  clip_x1;
    i32  clip_y1;
    f32  dpi_scale;
} SwCanvas;

static inline u32 sw_canvas__pack_rgb(u32 r, u32 g, u32 b) {
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static inline f32 sw_canvas__smoothstep(f32 e0, f32 e1, f32 x) {
    f32 span = e1 - e0;
    if (span <= 1e-6f) return x >= e0 ? 1.0f : 0.0f;
    f32 t = Clamp(0.0f, (x - e0) / span, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static inline b32 sw_canvas__color_eq(DrawColor a, DrawColor b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static inline b32 sw_canvas__sdf_is_flat_vgrad(const DrawSDFRect *r) {
    if (r->border > 0.0f || r->softness > 1.25f) return 0;
    if (r->radii[0] > 0.0f || r->radii[1] > 0.0f || r->radii[2] > 0.0f || r->radii[3] > 0.0f) {
        return 0;
    }
    return sw_canvas__color_eq(r->colors[0], r->colors[1]) &&
           sw_canvas__color_eq(r->colors[2], r->colors[3]);
}

static inline void sw_canvas_init(SwCanvas *c, u32 *pixels, i32 w, i32 h, f32 dpi_scale) {
    if (!c) return;
    c->pixels = pixels;
    c->w = w > 0 ? w : 0;
    c->h = h > 0 ? h : 0;
    c->dpi_scale = dpi_scale > 0.0f ? dpi_scale : 1.0f;
    c->clip_x0 = 0;
    c->clip_y0 = 0;
    c->clip_x1 = c->w;
    c->clip_y1 = c->h;
}

static inline void sw_canvas_reset_clip(SwCanvas *c) {
    if (!c) return;
    c->clip_x0 = 0;
    c->clip_y0 = 0;
    c->clip_x1 = c->w;
    c->clip_y1 = c->h;
}

static inline void sw_canvas_set_clip(SwCanvas *c, DrawRect r) {
    if (!c) return;
    if (r.w >= DRAW_STREAM_UNCLIPPED || r.h >= DRAW_STREAM_UNCLIPPED) {
        sw_canvas_reset_clip(c);
        return;
    }
    if (r.w <= 0 || r.h <= 0) {
        c->clip_x0 = 0;
        c->clip_y0 = 0;
        c->clip_x1 = 0;
        c->clip_y1 = 0;
        return;
    }
    f32 s = c->dpi_scale;
    i32 x0 = (i32)floorf((f32)r.x * s + 0.5f);
    i32 y0 = (i32)floorf((f32)r.y * s + 0.5f);
    i32 x1 = (i32)floorf((f32)(r.x + r.w) * s + 0.5f);
    i32 y1 = (i32)floorf((f32)(r.y + r.h) * s + 0.5f);
    c->clip_x0 = Clamp(0, x0, c->w);
    c->clip_y0 = Clamp(0, y0, c->h);
    c->clip_x1 = Clamp(c->clip_x0, x1, c->w);
    c->clip_y1 = Clamp(c->clip_y0, y1, c->h);
}

static inline void sw_canvas_clear(SwCanvas *c, DrawColor col) {
    if (!c || !c->pixels || c->w <= 0 || c->h <= 0) return;
    u32 px = sw_canvas__pack_rgb(col.r, col.g, col.b);
    usize n = (usize)c->w * (usize)c->h;
    for (usize i = 0; i < n; ++i) {
        c->pixels[i] = px;
    }
}

static inline u32 sw_canvas_blend_px(u32 dst, u32 sr, u32 sg, u32 sb, u32 sa) {
    if (sa == 0) return dst;
    if (sa >= 255) return sw_canvas__pack_rgb(sr, sg, sb);
    u32 inv = 255u - sa;
    u32 dr = (dst >> 16) & 0xFFu;
    u32 dg = (dst >> 8) & 0xFFu;
    u32 db = dst & 0xFFu;
    u32 r = (sr * sa + dr * inv + 127u) / 255u;
    u32 g = (sg * sa + dg * inv + 127u) / 255u;
    u32 b = (sb * sa + db * inv + 127u) / 255u;
    return sw_canvas__pack_rgb(r, g, b);
}

static inline void sw_canvas_fill_rect_grad_phys(SwCanvas *c, i32 x0, i32 y0, i32 x1, i32 y1,
                                                 DrawColor top_c, DrawColor bot_c) {
    if (!c || !c->pixels || (top_c.a == 0 && bot_c.a == 0)) return;
    i32 cx0 = Clamp(c->clip_x0, x0, c->clip_x1);
    i32 cy0 = Clamp(c->clip_y0, y0, c->clip_y1);
    i32 cx1 = Clamp(cx0, x1, c->clip_x1);
    i32 cy1 = Clamp(cy0, y1, c->clip_y1);
    if (cx1 <= cx0 || cy1 <= cy0) return;

    if (sw_canvas__color_eq(top_c, bot_c)) {
        if (top_c.a == 255) {
            u32 packed = sw_canvas__pack_rgb(top_c.r, top_c.g, top_c.b);
            for (i32 y = cy0; y < cy1; ++y) {
                u32 *row = c->pixels + (usize)y * (usize)c->w;
                for (i32 x = cx0; x < cx1; ++x) {
                    row[x] = packed;
                }
            }
        } else {
            for (i32 y = cy0; y < cy1; ++y) {
                u32 *row = c->pixels + (usize)y * (usize)c->w;
                for (i32 x = cx0; x < cx1; ++x) {
                    row[x] = sw_canvas_blend_px(row[x], top_c.r, top_c.g, top_c.b, top_c.a);
                }
            }
        }
        return;
    }

    i32 h = y1 - y0;
    f32 inv_h = h > 1 ? 1.0f / (f32)(h - 1) : 0.0f;
    for (i32 y = cy0; y < cy1; ++y) {
        f32 t = Clamp(0.0f, (f32)(y - y0) * inv_h, 1.0f);
        u32 sr = (u32)((f32)top_c.r + ((f32)bot_c.r - (f32)top_c.r) * t + 0.5f);
        u32 sg = (u32)((f32)top_c.g + ((f32)bot_c.g - (f32)top_c.g) * t + 0.5f);
        u32 sb = (u32)((f32)top_c.b + ((f32)bot_c.b - (f32)top_c.b) * t + 0.5f);
        u32 sa = (u32)((f32)top_c.a + ((f32)bot_c.a - (f32)top_c.a) * t + 0.5f);
        u32 *row = c->pixels + (usize)y * (usize)c->w;
        if (sa >= 255) {
            u32 packed = sw_canvas__pack_rgb(sr, sg, sb);
            for (i32 x = cx0; x < cx1; ++x) {
                row[x] = packed;
            }
        } else if (sa > 0) {
            for (i32 x = cx0; x < cx1; ++x) {
                row[x] = sw_canvas_blend_px(row[x], sr, sg, sb, sa);
            }
        }
    }
}

static inline void sw_canvas_draw_rect(SwCanvas *c, f32 x, f32 y, f32 w, f32 h, DrawColor col) {
    if (!c || !c->pixels || col.a == 0 || !(w > 0.0f && h > 0.0f)) return;
    f32 s = c->dpi_scale;
    i32 x0 = (i32)floorf(x * s + 0.5f);
    i32 y0 = (i32)floorf(y * s + 0.5f);
    i32 x1 = (i32)floorf((x + w) * s + 0.5f);
    i32 y1 = (i32)floorf((y + h) * s + 0.5f);
    if (x1 <= x0) x1 = x0 + 1;
    if (y1 <= y0) y1 = y0 + 1;
    sw_canvas_fill_rect_grad_phys(c, x0, y0, x1, y1, col, col);
}

static inline void sw_canvas_draw_sdf(SwCanvas *c, const DrawSDFRect *r) {
    if (!c || !c->pixels || !r || !(r->w > 0.0f && r->h > 0.0f)) return;
    f32 s = c->dpi_scale;
    if (sw_canvas__sdf_is_flat_vgrad(r)) {
        i32 x0 = (i32)floorf(r->x * s + 0.5f);
        i32 y0 = (i32)floorf(r->y * s + 0.5f);
        i32 x1 = (i32)floorf((r->x + r->w) * s + 0.5f);
        i32 y1 = (i32)floorf((r->y + r->h) * s + 0.5f);
        if (x1 <= x0) x1 = x0 + 1;
        if (y1 <= y0) y1 = y0 + 1;
        sw_canvas_fill_rect_grad_phys(c, x0, y0, x1, y1, r->colors[0], r->colors[2]);
        return;
    }

    DrawColor c0 = r->colors[0];
    DrawColor c1 = r->colors[1];
    DrawColor c2 = r->colors[2];
    DrawColor c3 = r->colors[3];
    if (c0.a == 0 && c1.a == 0 && c2.a == 0 && c3.a == 0) return;

    f32 bx = r->x * s;
    f32 by = r->y * s;
    f32 bw = r->w * s;
    f32 bh = r->h * s;
    f32 ext_x = bw * 0.5f;
    f32 ext_y = bh * 0.5f;
    f32 min_e = Min(ext_x, ext_y);
    f32 rad[4];
    f32 max_r = 0.0f;
    for (i32 i = 0; i < 4; ++i) {
        rad[i] = Clamp(0.0f, r->radii[i] * s, min_e);
        if (rad[i] > max_r) max_r = rad[i];
    }
    f32 border = r->border > 0.0f ? Max(1.0f, floorf(r->border * s + 0.5f)) : 0.0f;
    f32 edge_y = r->softness > 1.25f ? r->softness * s : 0.65f;
    if (edge_y < 0.5f) edge_y = 0.5f;

    f32 cx_f = bx + ext_x;
    f32 cy_f = by + ext_y;
    i32 px0 = Clamp(c->clip_x0, (i32)floorf(bx - edge_y), c->clip_x1);
    i32 py0 = Clamp(c->clip_y0, (i32)floorf(by - edge_y), c->clip_y1);
    i32 px1 = Clamp(px0, (i32)ceilf(bx + bw + edge_y), c->clip_x1);
    i32 py1 = Clamp(py0, (i32)ceilf(by + bh + edge_y), c->clip_y1);
    if (px1 <= px0 || py1 <= py0) return;

    f32 inv_ex = ext_x > 1e-6f ? 0.5f / ext_x : 0.0f;
    f32 inv_ey = ext_y > 1e-6f ? 0.5f / ext_y : 0.0f;
    b32 has_border = (border > 0.0f && border < min_e);
    b32 uniform_col = sw_canvas__color_eq(c0, c1) &&
                      sw_canvas__color_eq(c0, c2) &&
                      sw_canvas__color_eq(c0, c3);
    u32 packed_u = sw_canvas__pack_rgb(c0.r, c0.g, c0.b);

    for (i32 py = py0; py < py1; ++py) {
        f32 p_y = ((f32)py + 0.5f) - cy_f;
        f32 ap_y = fabsf(p_y);
        f32 uv_y = Clamp(0.0f, 0.5f + p_y * inv_ey, 1.0f);
        u32 *row = c->pixels + (usize)py * (usize)c->w;
        f32 r_left = p_y < 0.0f ? rad[0] : rad[3];
        f32 r_right = p_y < 0.0f ? rad[1] : rad[2];
        i32 fast_x0 = px1;
        i32 fast_x1 = px0;
        if (uniform_col && !has_border && ap_y <= ext_y - max_r - edge_y && ext_x > edge_y) {
            fast_x0 = Clamp(px0, (i32)ceilf(cx_f - (ext_x - edge_y) - 0.5f), px1);
            fast_x1 = Clamp(fast_x0, (i32)floorf(cx_f + (ext_x - edge_y) - 0.5f) + 1, px1);
        }
        for (i32 px = px0; px < px1; ++px) {
            if (px >= fast_x0 && px < fast_x1) {
                row[px] = (c0.a == 255) ? packed_u : sw_canvas_blend_px(row[px], c0.r, c0.g, c0.b, c0.a);
                continue;
            }
            f32 p_x = ((f32)px + 0.5f) - cx_f;
            f32 rad_c = p_x < 0.0f ? r_left : r_right;
            f32 qx = fabsf(p_x) - ext_x + rad_c;
            f32 qy = ap_y - ext_y + rad_c;
            f32 ox = Max(qx, 0.0f);
            f32 oy = Max(qy, 0.0f);
            f32 d = sqrtf(ox * ox + oy * oy) + Min(Max(qx, qy), 0.0f) - rad_c;
            f32 cov = 1.0f - sw_canvas__smoothstep(-edge_y, edge_y, d);
            if (cov <= 0.002f) continue;
            if (has_border) {
                cov *= sw_canvas__smoothstep(-edge_y, edge_y, d + border);
                if (cov <= 0.002f) continue;
            }
            u32 sr, sg, sb;
            f32 base_a;
            if (uniform_col) {
                sr = c0.r;
                sg = c0.g;
                sb = c0.b;
                base_a = (f32)c0.a;
            } else {
                f32 uv_x = Clamp(0.0f, 0.5f + p_x * inv_ex, 1.0f);
                f32 tr = (f32)c0.r + ((f32)c1.r - (f32)c0.r) * uv_x;
                f32 tg = (f32)c0.g + ((f32)c1.g - (f32)c0.g) * uv_x;
                f32 tb = (f32)c0.b + ((f32)c1.b - (f32)c0.b) * uv_x;
                f32 ta = (f32)c0.a + ((f32)c1.a - (f32)c0.a) * uv_x;
                f32 br = (f32)c3.r + ((f32)c2.r - (f32)c3.r) * uv_x;
                f32 bg = (f32)c3.g + ((f32)c2.g - (f32)c3.g) * uv_x;
                f32 bb = (f32)c3.b + ((f32)c2.b - (f32)c3.b) * uv_x;
                f32 ba = (f32)c3.a + ((f32)c2.a - (f32)c3.a) * uv_x;
                sr = (u32)(tr + (br - tr) * uv_y + 0.5f);
                sg = (u32)(tg + (bg - tg) * uv_y + 0.5f);
                sb = (u32)(tb + (bb - tb) * uv_y + 0.5f);
                base_a = ta + (ba - ta) * uv_y;
            }
            u32 sa = (u32)(base_a * cov + 0.5f);
            if (sa > 255u) sa = 255u;
            if (sa > 0) {
                row[px] = sw_canvas_blend_px(row[px], sr, sg, sb, sa);
            }
        }
    }
}

static inline void sw_canvas_blit_alpha_mask(SwCanvas *c, const u8 *atlas, i32 atlas_w, i32 atlas_h,
                                             i32 src_x, i32 src_y, i32 w, i32 h,
                                             i32 dst_x, i32 dst_y, i32 pix_step, i32 alpha_off,
                                             DrawColor col) {
    if (!c || !c->pixels || !atlas || col.a == 0 || w <= 0 || h <= 0 || pix_step <= 0) return;
    if (src_x < 0 || src_y < 0 || src_x + w > atlas_w || src_y + h > atlas_h) return;
    i32 x0 = Clamp(c->clip_x0, dst_x, c->clip_x1);
    i32 y0 = Clamp(c->clip_y0, dst_y, c->clip_y1);
    i32 x1 = Clamp(x0, dst_x + w, c->clip_x1);
    i32 y1 = Clamp(y0, dst_y + h, c->clip_y1);
    if (x1 <= x0 || y1 <= y0) return;
    usize row_stride = (usize)atlas_w * (usize)pix_step;
    for (i32 y = y0; y < y1; ++y) {
        const u8 *src = atlas + (usize)(src_y + (y - dst_y)) * row_stride +
                        (usize)(src_x + (x0 - dst_x)) * (usize)pix_step + (usize)alpha_off;
        u32 *dst = c->pixels + (usize)y * (usize)c->w + (usize)x0;
        i32 n = x1 - x0;
        for (i32 i = 0; i < n; ++i) {
            u32 ma = *src;
            src += pix_step;
            if (ma == 0) continue;
            u32 sa = (col.a == 255) ? ma : ((ma * (u32)col.a + 127u) / 255u);
            if (sa > 0) {
                dst[i] = sw_canvas_blend_px(dst[i], col.r, col.g, col.b, sa);
            }
        }
    }
}

static inline void sw_canvas_blit_r8_mask(SwCanvas *c, const u8 *atlas, i32 atlas_w, i32 atlas_h,
                                          i32 src_x, i32 src_y, i32 w, i32 h,
                                          i32 dst_x, i32 dst_y, DrawColor col) {
    sw_canvas_blit_alpha_mask(c, atlas, atlas_w, atlas_h, src_x, src_y, w, h, dst_x, dst_y, 1, 0, col);
}

static inline void sw_canvas_draw_rgba(SwCanvas *c, const u8 *rgba, i32 src_w, i32 src_h,
                                       i32 stride, f32 x, f32 y, f32 w, f32 h, DrawColor tint) {
    if (!c || !c->pixels || !rgba || src_w <= 0 || src_h <= 0 || !(w > 0.0f && h > 0.0f)) return;
    f32 s = c->dpi_scale;
    i32 dx0 = (i32)floorf(x * s + 0.5f);
    i32 dy0 = (i32)floorf(y * s + 0.5f);
    i32 dx1 = (i32)floorf((x + w) * s + 0.5f);
    i32 dy1 = (i32)floorf((y + h) * s + 0.5f);
    if (dx1 <= dx0) dx1 = dx0 + 1;
    if (dy1 <= dy0) dy1 = dy0 + 1;
    i32 cx0 = Max(c->clip_x0, dx0);
    i32 cy0 = Max(c->clip_y0, dy0);
    i32 cx1 = Min(c->clip_x1, dx1);
    i32 cy1 = Min(c->clip_y1, dy1);
    if (cx1 <= cx0 || cy1 <= cy0) return;
    i32 dw = dx1 - dx0;
    i32 dh = dy1 - dy0;
    for (i32 py = cy0; py < cy1; ++py) {
        i32 sy = (i32)(((i64)(py - dy0) * src_h) / dh);
        if (sy < 0) sy = 0;
        if (sy >= src_h) sy = src_h - 1;
        u32 *row = c->pixels + (usize)py * (usize)c->w;
        const u8 *srow = rgba + (usize)sy * (usize)stride;
        for (i32 px = cx0; px < cx1; ++px) {
            i32 sx = (i32)(((i64)(px - dx0) * src_w) / dw);
            if (sx < 0) sx = 0;
            if (sx >= src_w) sx = src_w - 1;
            const u8 *p = srow + (usize)sx * 4u;
            u32 r = (u32)p[0] * (u32)tint.r / 255u;
            u32 g = (u32)p[1] * (u32)tint.g / 255u;
            u32 b = (u32)p[2] * (u32)tint.b / 255u;
            u32 a = (u32)p[3] * (u32)tint.a / 255u;
            row[px] = sw_canvas_blend_px(row[px], r, g, b, a);
        }
    }
}

static inline void sw_canvas_draw_icon_atlas(SwCanvas *c, const u8 *atlas, i32 atlas_w, i32 atlas_h,
                                             i32 cell_px, i32 pad_px, i32 cols, i32 max_slots,
                                             i32 icon_id, DrawRect r, DrawColor col) {
    if (!c || !c->pixels || !atlas || icon_id <= UI_ICON_NONE || icon_id >= max_slots ||
        atlas_w <= 0 || atlas_h <= 0 || cell_px <= 0 || cols <= 0 || r.w <= 0 || r.h <= 0) {
        return;
    }
    i32 pitch = cell_px + pad_px * 2;
    i32 col_i = icon_id % cols;
    i32 row_i = icon_id / cols;
    i32 ox = col_i * pitch + pad_px;
    i32 oy = row_i * pitch + pad_px;
    f32 cx = ((f32)r.x + (f32)r.w * 0.5f) * c->dpi_scale;
    f32 cy = ((f32)r.y + (f32)r.h * 0.5f) * c->dpi_scale;
    i32 x0 = (i32)floorf(cx - (f32)cell_px * 0.5f + 0.5f);
    i32 y0 = (i32)floorf(cy - (f32)cell_px * 0.5f + 0.5f);
    sw_canvas_blit_r8_mask(c, atlas, atlas_w, atlas_h, ox, oy, cell_px, cell_px, x0, y0, col);
}

#endif
