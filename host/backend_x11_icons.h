/*
 * Analytical SDF 8x8-supersampled, pixel-grid-aligned UI icon atlas.
 *
 * Shared by both host/backend_x11_gl.c (OpenGL) and host/backend_win32_d3d11.c (Direct3D 11).
 * Rasterized at native physical DPI cell resolution (`cell_px = round(20 * dpi_scale)`) so
 * every icon renders 1:1 on the physical pixel grid without nearest-neighbor downscaling blur
 * or HiDPI stretching.
 */

#ifndef FASTC_BACKEND_X11_ICONS_H
#define FASTC_BACKEND_X11_ICONS_H

enum {
    ICON_DESIGN_PX   = 20,
    ICON_PAD_PX      = 1,
    ICON_ATLAS_COLS  = 8,
    ICON_ATLAS_ROWS  = 4,
    ICON_ATLAS_SLOTS = ICON_ATLAS_COLS * ICON_ATLAS_ROWS,
};

#ifndef FASTC_ICONS_NO_GL
static GLuint g_icon_atlas_tex = 0;
static int    g_icon_cell_px   = ICON_DESIGN_PX;
static int    g_icon_atlas_w   = 0;
static int    g_icon_atlas_h   = 0;
#endif

static float ic_min(float a, float b) { return a < b ? a : b; }
static float ic_max(float a, float b) { return a > b ? a : b; }
static float ic_clamp(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }

/* Signed distance to capsule (rounded-cap line segment from (ax,ay) to (bx,by) with radius r). */
static float ic_sd_seg(float px, float py, float ax, float ay, float bx, float by, float r) {
    float pax = px - ax, pay = py - ay;
    float bax = bx - ax, bay = by - ay;
    float denom = bax * bax + bay * bay;
    float h = denom > 1e-6f ? ic_clamp((pax * bax + pay * bay) / denom, 0.0f, 1.0f) : 0.0f;
    float dx = pax - bax * h;
    float dy = pay - bay * h;
    return sqrtf(dx * dx + dy * dy) - r;
}

/* Signed distance to axis-aligned rounded box centered at (cx,cy) with half-extents (hx,hy) and corner radius r. */
static float ic_sd_rbox(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float qx = fabsf(px - cx) - (hx - r);
    float qy = fabsf(py - cy) - (hy - r);
    float ox = ic_max(qx, 0.0f);
    float oy = ic_max(qy, 0.0f);
    return sqrtf(ox * ox + oy * oy) + ic_min(ic_max(qx, qy), 0.0f) - r;
}

/* Signed distance to circle centered at (cx,cy) with radius r. */
static float ic_sd_circle(float px, float py, float cx, float cy, float r) {
    float dx = px - cx, dy = py - cy;
    return sqrtf(dx * dx + dy * dy) - r;
}

/* Signed distance to filled triangle (p0, p1, p2) with slight corner rounding `round_r`. */
static float ic_sd_tri(float px, float py,
                       float x0, float y0, float x1, float y1, float x2, float y2,
                       float round_r) {
    float e0x = x1 - x0, e0y = y1 - y0;
    float e1x = x2 - x1, e1y = y2 - y1;
    float e2x = x0 - x2, e2y = y0 - y2;
    float v0x = px - x0, v0y = py - y0;
    float v1x = px - x1, v1y = py - y1;
    float v2x = px - x2, v2y = py - y2;

    float h0 = ic_clamp((v0x * e0x + v0y * e0y) / (e0x * e0x + e0y * e0y), 0.0f, 1.0f);
    float h1 = ic_clamp((v1x * e1x + v1y * e1y) / (e1x * e1x + e1y * e1y), 0.0f, 1.0f);
    float h2 = ic_clamp((v2x * e2x + v2y * e2y) / (e2x * e2x + e2y * e2y), 0.0f, 1.0f);
    float pq0x = v0x - e0x * h0, pq0y = v0y - e0y * h0;
    float pq1x = v1x - e1x * h1, pq1y = v1y - e1y * h1;
    float pq2x = v2x - e2x * h2, pq2y = v2y - e2y * h2;

    float s = (e0x * e2y - e0y * e2x) < 0.0f ? -1.0f : 1.0f;
    float d0 = pq0x * pq0x + pq0y * pq0y;
    float d1 = pq1x * pq1x + pq1y * pq1y;
    float d2 = pq2x * pq2x + pq2y * pq2y;
    float c0 = s * (v0x * e0y - v0y * e0x);
    float c1 = s * (v1x * e1y - v1y * e1x);
    float c2 = s * (v2x * e2y - v2y * e2x);

    float min_d = ic_min(d0, ic_min(d1, d2));
    float min_c = ic_min(c0, ic_min(c1, c2));
    return (min_c > 0.0f ? -sqrtf(min_d) : sqrtf(min_d)) - round_r;
}

/* Signed distance to circular arc centered at (cx,cy), radius R, angles a0..a1 (radians, a0 < a1), stroke half-width hr. */
static float ic_sd_arc(float px, float py, float cx, float cy, float R, float a0, float a1, float hr) {
    float dx = px - cx, dy = py - cy;
    float ang = atan2f(dy, dx);
    float mid = 0.5f * (a0 + a1);
    float half = 0.5f * (a1 - a0);
    float diff = ang - mid;
    while (diff >  3.14159265f) diff -= 6.28318530f;
    while (diff < -3.14159265f) diff += 6.28318530f;
    if (fabsf(diff) <= half) {
        return fabsf(sqrtf(dx * dx + dy * dy) - R) - hr;
    }
    float x0 = cx + cosf(a0) * R, y0 = cy + sinf(a0) * R;
    float x1 = cx + cosf(a1) * R, y1 = cy + sinf(a1) * R;
    float d0 = sqrtf((px - x0) * (px - x0) + (py - y0) * (py - y0));
    float d1 = sqrtf((px - x1) * (px - x1) + (py - y1) * (py - y1));
    return ic_min(d0, d1) - hr;
}

/* Evaluate coverage [0..1] for general UI / windowing icons (IDs 1..12).
 * In logical 20x20 space [-10..+10], pixel boundaries are integers and pixel centers are at .5. */
static float icon_sample_ui(i32 id, float x, float y) {
    float d = 100.0f;
    float tint = 0.0f;
    const float sr = 0.65f; /* crisp 1.30px stroke */
    switch (id) {
        case UI_ICON_CHEVRON_LEFT:
            d = ic_min(ic_sd_seg(x, y, 2.0f, -3.5f, -1.5f, 0.0f, sr),
                       ic_sd_seg(x, y, -1.5f, 0.0f, 2.0f, 3.5f, sr));
            break;
        case UI_ICON_CHEVRON_RIGHT:
            d = ic_min(ic_sd_seg(x, y, -2.0f, -3.5f, 1.5f, 0.0f, sr),
                       ic_sd_seg(x, y, 1.5f, 0.0f, -2.0f, 3.5f, sr));
            break;
        case UI_ICON_CHEVRON_DOWN:
            d = ic_min(ic_sd_seg(x, y, -3.5f, -1.5f, 0.0f, 2.0f, sr),
                       ic_sd_seg(x, y, 0.0f, 2.0f, 3.5f, -1.5f, sr));
            break;
        case UI_ICON_CHEVRON_UP:
            d = ic_min(ic_sd_seg(x, y, -3.5f, 1.5f, 0.0f, -2.0f, sr),
                       ic_sd_seg(x, y, 0.0f, -2.0f, 3.5f, 1.5f, sr));
            break;
        case UI_ICON_CLOSE:
            d = ic_min(ic_sd_seg(x, y, -3.5f, -3.5f, 3.5f, 3.5f, 0.66f),
                       ic_sd_seg(x, y, 3.5f, -3.5f, -3.5f, 3.5f, 0.66f));
            break;
        case UI_ICON_SPLIT_V: {
            float outer = fabsf(ic_sd_rbox(x, y, 0.0f, 0.0f, 5.5f, 4.5f, 0.8f)) - 0.52f;
            float mid   = ic_sd_seg(x, y, 0.5f, -4.5f, 0.5f, 4.5f, 0.50f);
            d = ic_min(outer, mid);
            if (ic_sd_rbox(x, y, 3.0f, 0.0f, 2.2f, 4.0f, 0.2f) <= 0.0f) tint = 0.26f;
            break;
        }
        case UI_ICON_SPLIT_H: {
            float outer = fabsf(ic_sd_rbox(x, y, 0.0f, 0.0f, 5.5f, 4.5f, 0.8f)) - 0.52f;
            float mid   = ic_sd_seg(x, y, -5.5f, 0.5f, 5.5f, 0.5f, 0.50f);
            d = ic_min(outer, mid);
            if (ic_sd_rbox(x, y, 0.0f, 2.5f, 5.0f, 1.8f, 0.2f) <= 0.0f) tint = 0.26f;
            break;
        }
        case UI_ICON_MORE:
            d = ic_min(ic_sd_circle(x, y, -4.5f, 0.5f, 1.15f),
                ic_min(ic_sd_circle(x, y,  0.5f, 0.5f, 1.15f),
                       ic_sd_circle(x, y,  5.5f, 0.5f, 1.15f)));
            break;
        case UI_ICON_CHECK:
            d = ic_min(ic_sd_seg(x, y, -4.0f, 0.5f, -1.2f, 3.3f, 0.72f),
                       ic_sd_seg(x, y, -1.2f, 3.3f,  4.2f, -3.2f, 0.72f));
            break;
        case UI_ICON_PLUS:
            d = ic_min(ic_sd_seg(x, y, -3.8f, 0.5f, 4.8f, 0.5f, 0.62f),
                       ic_sd_seg(x, y,  0.5f, -3.8f, 0.5f, 4.8f, 0.62f));
            break;
        case UI_ICON_FLOAT: {
            float front = fabsf(ic_sd_rbox(x, y, 1.5f, -1.5f, 4.0f, 3.5f, 0.6f)) - 0.52f;
            float fbar  = ic_sd_rbox(x, y, 1.5f, -4.0f, 3.8f, 1.0f, 0.1f);
            float back  = fabsf(ic_sd_rbox(x, y, -1.5f, 1.5f, 4.0f, 3.5f, 0.6f)) - 0.50f;
            if (ic_sd_rbox(x, y, 1.5f, -1.5f, 3.5f, 3.0f, 0.3f) > 0.0f && back <= 0.0f) tint = 0.65f;
            d = ic_min(front, fbar);
            break;
        }
        case UI_ICON_DOCK: {
            float outer = fabsf(ic_sd_rbox(x, y, 0.0f, 0.0f, 5.5f, 4.5f, 0.8f)) - 0.52f;
            float bar   = ic_sd_seg(x, y, -5.5f, -2.5f, 5.5f, -2.5f, 0.50f);
            float arr   = ic_min(ic_sd_seg(x, y, 0.5f, 3.2f, 0.5f, -0.5f, 0.58f),
                          ic_min(ic_sd_seg(x, y, -1.8f, 1.4f, 0.5f, -0.5f, 0.58f),
                                 ic_sd_seg(x, y,  2.8f, 1.4f, 0.5f, -0.5f, 0.58f)));
            d = ic_min(outer, ic_min(bar, arr));
            if (ic_sd_rbox(x, y, 0.0f, -3.5f, 5.0f, 1.0f, 0.1f) <= 0.0f) tint = 0.28f;
            break;
        }
        default:
            return 0.0f;
    }
    return d <= 0.0f ? 1.0f : tint;
}

/* Evaluate coverage [0..1] for media / utility icons (IDs 13..29). */
static float icon_sample_media(i32 id, float x, float y) {
    float d = 100.0f;
    float tint = 0.0f;
    const float sr = 0.62f;
    switch (id) {
        case UI_ICON_PLAY:
            d = ic_sd_tri(x, y, -3.0f, -5.0f, 5.0f, 0.0f, -3.0f, 5.0f, 0.22f);
            break;
        case UI_ICON_PAUSE:
            /* Exact integer-bounded 3x10px bars: [-4..-1] and [+1..+4] x [-5..+5]. */
            d = ic_min(ic_sd_rbox(x, y, -2.5f, 0.0f, 1.5f, 5.0f, 0.30f),
                       ic_sd_rbox(x, y,  2.5f, 0.0f, 1.5f, 5.0f, 0.30f));
            break;
        case UI_ICON_SKIP_PREV: {
            float bar = ic_sd_rbox(x, y, -4.0f, 0.0f, 1.0f, 4.5f, 0.18f);
            float tri = ic_sd_tri(x, y, -2.4f, 0.0f, 5.0f, -4.5f, 5.0f, 4.5f, 0.18f);
            d = ic_min(bar, tri);
            break;
        }
        case UI_ICON_SKIP_NEXT: {
            float tri = ic_sd_tri(x, y, -5.0f, -4.5f, 2.4f, 0.0f, -5.0f, 4.5f, 0.18f);
            float bar = ic_sd_rbox(x, y, 4.0f, 0.0f, 1.0f, 4.5f, 0.18f);
            d = ic_min(tri, bar);
            break;
        }
        case UI_ICON_VOLUME:
        case UI_ICON_VOLUME_MUTE: {
            float body = ic_sd_rbox(x, y, -4.5f, 0.0f, 1.5f, 2.0f, 0.22f);
            float cone = ic_min(ic_sd_tri(x, y, -3.4f, -2.0f, 0.5f, -5.0f, 0.5f, 5.0f, 0.16f),
                                ic_sd_tri(x, y, -3.4f, -2.0f, 0.5f,  5.0f, -3.4f, 2.0f, 0.16f));
            d = ic_min(body, cone);
            if (id == UI_ICON_VOLUME) {
                float w1 = ic_sd_arc(x, y, 0.4f, 0.0f, 3.0f, -0.78f, 0.78f, 0.60f);
                float w2 = ic_sd_arc(x, y, 0.4f, 0.0f, 5.5f, -0.82f, 0.82f, 0.60f);
                d = ic_min(d, ic_min(w1, w2));
            } else {
                float x1 = ic_sd_seg(x, y, 2.5f, -2.5f, 6.5f, 2.5f, 0.66f);
                float x2 = ic_sd_seg(x, y, 6.5f, -2.5f, 2.5f, 2.5f, 0.66f);
                d = ic_min(d, ic_min(x1, x2));
            }
            break;
        }
        case UI_ICON_REPEAT:
        case UI_ICON_REPEAT_ONE: {
            float top = ic_min(ic_sd_seg(x, y, -4.0f, -3.5f, 4.0f, -3.5f, sr),
                        ic_min(ic_sd_arc(x, y, -4.0f, -2.0f, 1.5f, -3.14159f, -1.5708f, sr),
                               ic_sd_seg(x, y, -5.5f, -2.0f, -5.5f, -0.5f, sr)));
            float a1  = ic_min(ic_sd_seg(x, y, 2.2f, -5.4f, 4.4f, -3.5f, sr),
                               ic_sd_seg(x, y, 2.2f, -1.6f, 4.4f, -3.5f, sr));
            float bot = ic_min(ic_sd_seg(x, y, 4.0f, 3.5f, -4.0f, 3.5f, sr),
                        ic_min(ic_sd_arc(x, y, 4.0f, 2.0f, 1.5f, 0.0f, 1.5708f, sr),
                               ic_sd_seg(x, y, 5.5f, 2.0f, 5.5f, 0.5f, sr)));
            float a2  = ic_min(ic_sd_seg(x, y, -2.2f, 1.6f, -4.4f, 3.5f, sr),
                               ic_sd_seg(x, y, -2.2f, 5.4f, -4.4f, 3.5f, sr));
            d = ic_min(ic_min(top, a1), ic_min(bot, a2));
            if (id == UI_ICON_REPEAT_ONE) {
                d = ic_min(d, ic_sd_seg(x, y, 0.5f, -1.5f, 0.5f, 1.5f, 0.66f));
            }
            break;
        }
        case UI_ICON_SHUFFLE: {
            float p1 = ic_min(ic_sd_seg(x, y, -5.5f,  3.5f, -2.4f,  3.5f, sr),
                       ic_min(ic_sd_seg(x, y, -2.4f,  3.5f,  2.0f, -3.5f, sr),
                              ic_sd_seg(x, y,  2.0f, -3.5f,  4.8f, -3.5f, sr)));
            float h1 = ic_min(ic_sd_seg(x, y,  3.0f, -5.3f,  5.2f, -3.5f, sr),
                              ic_sd_seg(x, y,  3.0f, -1.7f,  5.2f, -3.5f, sr));
            float p2 = ic_min(ic_sd_seg(x, y, -5.5f, -3.5f, -2.4f, -3.5f, sr),
                       ic_min(ic_sd_seg(x, y, -2.4f, -3.5f,  2.0f,  3.5f, sr),
                              ic_sd_seg(x, y,  2.0f,  3.5f,  4.8f,  3.5f, sr)));
            float h2 = ic_min(ic_sd_seg(x, y,  3.0f,  1.7f,  5.2f,  3.5f, sr),
                              ic_sd_seg(x, y,  3.0f,  5.3f,  5.2f,  3.5f, sr));
            d = ic_min(ic_min(p1, h1), ic_min(p2, h2));
            break;
        }
        case UI_ICON_FOLDER: {
            float top1 = ic_sd_seg(x, y, -5.5f, -4.5f, -1.5f, -4.5f, sr);
            float diag = ic_sd_seg(x, y, -1.5f, -4.5f,  0.2f, -2.5f, sr);
            float top2 = ic_sd_seg(x, y,  0.2f, -2.5f,  5.5f, -2.5f, sr);
            float rght = ic_sd_seg(x, y,  5.5f, -2.5f,  5.5f,  4.5f, sr);
            float bot  = ic_sd_seg(x, y,  5.5f,  4.5f, -5.5f,  4.5f, sr);
            float left = ic_sd_seg(x, y, -5.5f,  4.5f, -5.5f, -4.5f, sr);
            d = ic_min(ic_min(top1, diag), ic_min(ic_min(top2, rght), ic_min(bot, left)));
            if (ic_sd_rbox(x, y, 0.0f, 1.0f, 5.0f, 3.0f, 0.2f) <= 0.0f) tint = 0.20f;
            break;
        }
        case UI_ICON_REFRESH: {
            float arc = ic_sd_arc(x, y, 0.0f, 0.0f, 4.5f, -0.35f, 4.55f, sr);
            float ax = cosf(-0.35f) * 4.5f, ay = sinf(-0.35f) * 4.5f;
            float h1 = ic_sd_seg(x, y, ax - 2.8f, ay - 0.5f, ax + 0.3f, ay + 0.3f, sr);
            float h2 = ic_sd_seg(x, y, ax + 0.2f, ay - 2.8f, ax + 0.3f, ay + 0.3f, sr);
            d = ic_min(arc, ic_min(h1, h2));
            break;
        }
        case UI_ICON_SEARCH: {
            float ring = fabsf(ic_sd_circle(x, y, -1.2f, -1.2f, 3.6f)) - 0.64f;
            float stem = ic_sd_seg(x, y, 1.6f, 1.6f, 5.2f, 5.2f, 0.74f);
            d = ic_min(ring, stem);
            break;
        }
        case UI_ICON_CROP_IN: {
            float b1 = ic_sd_seg(x, y, -3.5f, -4.5f, -3.5f,  4.5f, 0.66f);
            float b2 = ic_sd_seg(x, y, -3.5f, -4.5f,  0.2f, -4.5f, sr);
            float b3 = ic_sd_seg(x, y, -3.5f,  4.5f,  0.2f,  4.5f, sr);
            float a0 = ic_sd_seg(x, y,  0.0f,  0.5f,  4.4f,  0.5f, sr);
            float a1 = ic_sd_seg(x, y,  2.2f, -1.7f,  4.5f,  0.5f, sr);
            float a2 = ic_sd_seg(x, y,  2.2f,  2.7f,  4.5f,  0.5f, sr);
            d = ic_min(ic_min(b1, ic_min(b2, b3)), ic_min(a0, ic_min(a1, a2)));
            break;
        }
        case UI_ICON_CROP_OUT: {
            float b1 = ic_sd_seg(x, y,  3.5f, -4.5f,  3.5f,  4.5f, 0.66f);
            float b2 = ic_sd_seg(x, y, -0.2f, -4.5f,  3.5f, -4.5f, sr);
            float b3 = ic_sd_seg(x, y, -0.2f,  4.5f,  3.5f,  4.5f, sr);
            float a0 = ic_sd_seg(x, y, -4.4f,  0.5f,  0.0f,  0.5f, sr);
            float a1 = ic_sd_seg(x, y, -2.2f, -1.7f, -4.5f,  0.5f, sr);
            float a2 = ic_sd_seg(x, y, -2.2f,  2.7f, -4.5f,  0.5f, sr);
            d = ic_min(ic_min(b1, ic_min(b2, b3)), ic_min(a0, ic_min(a1, a2)));
            break;
        }
        case UI_ICON_COMMAND: {
            float c1 = ic_sd_seg(x, y, -5.0f, -3.3f, -1.2f, 0.0f, 0.68f);
            float c2 = ic_sd_seg(x, y, -1.2f,  0.0f, -5.0f, 3.3f, 0.68f);
            float u1 = ic_sd_seg(x, y,  0.6f,  3.5f,  5.2f, 3.5f, 0.66f);
            d = ic_min(ic_min(c1, c2), u1);
            break;
        }
        case UI_ICON_ARROW_RIGHT: {
            float a0 = ic_sd_seg(x, y, -4.2f,  0.5f, 3.8f, 0.5f, sr);
            float a1 = ic_sd_seg(x, y,  1.2f, -2.3f, 4.1f, 0.5f, sr);
            float a2 = ic_sd_seg(x, y,  1.2f,  3.3f, 4.1f, 0.5f, sr);
            d = ic_min(a0, ic_min(a1, a2));
            break;
        }
        case UI_ICON_PIN_UP: {
            /* Centered at x=+0.5 so a 1-DIP vertical needle at screen x = ix aligns bit-for-bit
             * symmetrically with the sharp apex at 100%, 125%, 150%, 175%, and 200% DPI. */
            float cx = 0.5f;
            float body = ic_sd_circle(x, y, cx, 2.6f, 4.0f);
            float tip  = ic_sd_tri(x, y, cx, -6.2f, cx - 3.56f, 0.78f, cx + 3.56f, 0.78f, 0.0f);
            d = ic_min(body, tip);
            break;
        }
        case UI_ICON_GEAR: {
            /* Crisp 8-tooth settings gear centered at (0, 0) with clean inner bore. */
            float body = ic_sd_circle(x, y, 0.0f, 0.0f, 4.6f);
            static const float GX[8] = { 1.0f, 0.70710678f, 0.0f, -0.70710678f, -1.0f, -0.70710678f, 0.0f, 0.70710678f };
            static const float GY[8] = { 0.0f, 0.70710678f, 1.0f,  0.70710678f,  0.0f, -0.70710678f, -1.0f, -0.70710678f };
            for (i32 ti = 0; ti < 8; ++ti) {
                float tooth = ic_sd_seg(x, y, GX[ti] * 3.8f, GY[ti] * 3.8f, GX[ti] * 5.7f, GY[ti] * 5.7f, 1.05f);
                body = ic_min(body, tooth);
            }
            float hole = ic_sd_circle(x, y, 0.0f, 0.0f, 2.15f);
            d = ic_max(body, -hole);
            break;
        }
        default:
            return 0.0f;
    }
    return d <= 0.0f ? 1.0f : tint;
}

static int icon_cell_for_dpi(float dpi_scale) {
    int c = (int)floorf((float)ICON_DESIGN_PX * dpi_scale + 0.5f);
    if (c < 16) c = 16;
    if (c > 80) c = 80;
    return c;
}

/* Rasterize pure-alpha R8 icon atlas (atlas_w * atlas_h bytes, zeroed by caller) at physical cell_px. */
static void icon_atlas_render_alpha(unsigned char *alpha, int cell_px) {
    const int pitch = cell_px + ICON_PAD_PX * 2;
    const int atlas_w = ICON_ATLAS_COLS * pitch;
    const float inv_s = (float)ICON_DESIGN_PX / (float)cell_px;
    const float half_design = (float)ICON_DESIGN_PX * 0.5f;
    static const float OFF[8] = {
        0.0625f, 0.1875f, 0.3125f, 0.4375f,
        0.5625f, 0.6875f, 0.8125f, 0.9375f
    };

    for (i32 id = 1; id < ICON_ATLAS_SLOTS; ++id) {
        int col = id % ICON_ATLAS_COLS;
        int row = id / ICON_ATLAS_COLS;
        int ox = col * pitch + ICON_PAD_PX;
        int oy = row * pitch + ICON_PAD_PX;
        for (int py = 0; py < cell_px; ++py) {
            for (int px = 0; px < cell_px; ++px) {
                float sum = 0.0f;
                for (int sy = 0; sy < 8; ++sy) {
                    float fy = ((float)py + OFF[sy]) * inv_s - half_design;
                    for (int sx = 0; sx < 8; ++sx) {
                        float fx = ((float)px + OFF[sx]) * inv_s - half_design;
                        sum += (id <= UI_ICON_DOCK) ? icon_sample_ui(id, fx, fy)
                                                    : icon_sample_media(id, fx, fy);
                    }
                }
                float cov = sum * (1.0f / 64.0f);
                if (cov > 0.002f) {
                    /* Restrained dark-UI gamma curve (keeps edges crisp without swelling halos). */
                    float gc = powf(ic_clamp(cov, 0.0f, 1.0f), 1.0f / 1.12f);
                    int a = (int)(gc * 255.0f + 0.5f);
                    if (a > 255) a = 255;
                    alpha[(usize)(oy + py) * (usize)atlas_w + (usize)(ox + px)] = (unsigned char)a;
                }
            }
        }
    }
}

#ifndef FASTC_ICONS_NO_GL
static void icon_atlas_rebuild(float dpi_scale) {
    if (g_headless) return;
    int cell_px = icon_cell_for_dpi(dpi_scale);
    if (g_icon_atlas_tex && g_icon_cell_px == cell_px) return;

    int pitch = cell_px + ICON_PAD_PX * 2;
    int aw = ICON_ATLAS_COLS * pitch;
    int ah = ICON_ATLAS_ROWS * pitch;
    unsigned char *alpha = (unsigned char *)os_mem_calloc((usize)aw * (usize)ah, 1u);
    unsigned char *rgba  = (unsigned char *)os_mem_calloc((usize)aw * (usize)ah, 4u);
    if (!alpha || !rgba) {
        os_mem_free(alpha);
        os_mem_free(rgba);
        return;
    }
    icon_atlas_render_alpha(alpha, cell_px);
    usize total = (usize)aw * (usize)ah;
    for (usize i = 0; i < total; ++i) {
        if (alpha[i]) {
            rgba[i * 4 + 0] = 255;
            rgba[i * 4 + 1] = 255;
            rgba[i * 4 + 2] = 255;
            rgba[i * 4 + 3] = alpha[i];
        }
    }
    os_mem_free(alpha);

    if (!g_icon_atlas_tex) glGenTextures(1, &g_icon_atlas_tex);
    glBindTexture(GL_TEXTURE_2D, g_icon_atlas_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, aw, ah, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    os_mem_free(rgba);

    g_icon_cell_px = cell_px;
    g_icon_atlas_w = aw;
    g_icon_atlas_h = ah;
}

static void icon_atlas_shutdown(void) {
    if (g_icon_atlas_tex) {
        glDeleteTextures(1, &g_icon_atlas_tex);
        g_icon_atlas_tex = 0;
    }
    g_icon_atlas_w = g_icon_atlas_h = 0;
}

static void gl_draw_ui_icon(i32 icon_id, DrawRect r, DrawColor c, float dpi_scale) {
    if (icon_id <= UI_ICON_NONE || icon_id >= ICON_ATLAS_SLOTS || !g_icon_atlas_tex || g_icon_atlas_w <= 0) return;
    int pitch = g_icon_cell_px + ICON_PAD_PX * 2;
    int col = icon_id % ICON_ATLAS_COLS;
    int row = icon_id / ICON_ATLAS_COLS;
    int ox = col * pitch + ICON_PAD_PX;
    int oy = row * pitch + ICON_PAD_PX;

    float s0 = (float)ox / (float)g_icon_atlas_w;
    float t0 = (float)oy / (float)g_icon_atlas_h;
    float s1 = (float)(ox + g_icon_cell_px) / (float)g_icon_atlas_w;
    float t1 = (float)(oy + g_icon_cell_px) / (float)g_icon_atlas_h;

    float cx = ((float)r.x + (float)r.w * 0.5f) * dpi_scale;
    float cy = ((float)r.y + (float)r.h * 0.5f) * dpi_scale;
    float x0 = floorf(cx - (float)g_icon_cell_px * 0.5f + 0.5f);
    float y0 = floorf(cy - (float)g_icon_cell_px * 0.5f + 0.5f);
    float x1 = x0 + (float)g_icon_cell_px;
    float y1 = y0 + (float)g_icon_cell_px;

    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, g_icon_atlas_tex);
    glColor4ub(c.r, c.g, c.b, c.a);
    glBegin(GL_QUADS);
    glTexCoord2f(s0, t0);
    glVertex2f(x0, y0);
    glTexCoord2f(s1, t0);
    glVertex2f(x1, y0);
    glTexCoord2f(s1, t1);
    glVertex2f(x1, y1);
    glTexCoord2f(s0, t1);
    glVertex2f(x0, y1);
    glEnd();
}
#endif /* FASTC_ICONS_NO_GL */

#endif /* FASTC_BACKEND_X11_ICONS_H */
