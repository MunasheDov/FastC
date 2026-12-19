/*
 * Analytical SDF 4x4-supersampled anti-aliased UI icon atlas for backend_x11_gl.c.
 *
 * Baked once at GL startup into a single RGBA alpha-mask texture (1:1 pixel-snapped
 * rendering, zero shader overhead, dark-UI gamma compensation matching FreeType text).
 */

#ifndef FASTC_BACKEND_X11_ICONS_H
#define FASTC_BACKEND_X11_ICONS_H

enum {
    ICON_CELL_PX  = 20,
    ICON_PAD_PX   = 1,
    ICON_PITCH_PX = ICON_CELL_PX + ICON_PAD_PX * 2,
    ICON_ATLAS_COLS = 8,
    ICON_ATLAS_ROWS = 4,
    ICON_ATLAS_SLOTS = ICON_ATLAS_COLS * ICON_ATLAS_ROWS,
    ICON_ATLAS_W  = ICON_ATLAS_COLS * ICON_PITCH_PX,
    ICON_ATLAS_H  = ICON_ATLAS_ROWS * ICON_PITCH_PX,
};

#ifndef FASTC_ICONS_NO_GL
static GLuint g_icon_atlas_tex = 0;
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

/* Evaluate coverage [0..1] for general UI / windowing icons (IDs 1..12). */
static float icon_sample_ui(i32 id, float x, float y) {
    float d = 100.0f;
    float tint = 0.0f;
    const float sr = 0.72f; /* crisp 1.44px stroke weight */
    switch (id) {
        case UI_ICON_CHEVRON_LEFT:
            d = ic_min(ic_sd_seg(x, y, 2.2f, -4.0f, -2.0f, 0.0f, sr),
                       ic_sd_seg(x, y, -2.0f, 0.0f, 2.2f, 4.0f, sr));
            break;
        case UI_ICON_CHEVRON_RIGHT:
            d = ic_min(ic_sd_seg(x, y, -2.2f, -4.0f, 2.0f, 0.0f, sr),
                       ic_sd_seg(x, y, 2.0f, 0.0f, -2.2f, 4.0f, sr));
            break;
        case UI_ICON_CHEVRON_DOWN:
            d = ic_min(ic_sd_seg(x, y, -3.8f, -1.8f, 0.0f, 2.2f, sr),
                       ic_sd_seg(x, y, 0.0f, 2.2f, 3.8f, -1.8f, sr));
            break;
        case UI_ICON_CHEVRON_UP:
            d = ic_min(ic_sd_seg(x, y, -3.8f, 2.0f, 0.0f, -2.0f, sr),
                       ic_sd_seg(x, y, 0.0f, -2.0f, 3.8f, 2.0f, sr));
            break;
        case UI_ICON_CLOSE:
            d = ic_min(ic_sd_seg(x, y, -3.5f, -3.5f, 3.5f, 3.5f, sr),
                       ic_sd_seg(x, y, 3.5f, -3.5f, -3.5f, 3.5f, sr));
            break;
        case UI_ICON_SPLIT_V: {
            float outer = fabsf(ic_sd_rbox(x, y, 0.0f, 0.0f, 6.0f, 5.0f, 1.2f)) - 0.58f;
            float mid   = ic_sd_seg(x, y, 0.0f, -4.8f, 0.0f, 4.8f, 0.55f);
            d = ic_min(outer, mid);
            if (ic_sd_rbox(x, y, 3.0f, 0.0f, 2.6f, 4.4f, 0.4f) <= 0.0f) tint = 0.28f;
            break;
        }
        case UI_ICON_SPLIT_H: {
            float outer = fabsf(ic_sd_rbox(x, y, 0.0f, 0.0f, 6.0f, 5.0f, 1.2f)) - 0.58f;
            float mid   = ic_sd_seg(x, y, -5.8f, 0.0f, 5.8f, 0.0f, 0.55f);
            d = ic_min(outer, mid);
            if (ic_sd_rbox(x, y, 0.0f, 2.5f, 5.4f, 2.0f, 0.4f) <= 0.0f) tint = 0.28f;
            break;
        }
        case UI_ICON_MORE:
            d = ic_min(ic_sd_circle(x, y, -4.5f, 0.0f, 1.25f),
                ic_min(ic_sd_circle(x, y,  0.0f, 0.0f, 1.25f),
                       ic_sd_circle(x, y,  4.5f, 0.0f, 1.25f)));
            break;
        case UI_ICON_CHECK:
            d = ic_min(ic_sd_seg(x, y, -4.0f, 0.3f, -1.1f, 3.3f, 0.80f),
                       ic_sd_seg(x, y, -1.1f, 3.3f,  4.3f, -3.2f, 0.80f));
            break;
        case UI_ICON_PLUS:
            d = ic_min(ic_sd_seg(x, y, -4.2f, 0.0f, 4.2f, 0.0f, 0.72f),
                       ic_sd_seg(x, y,  0.0f, -4.2f, 0.0f, 4.2f, 0.72f));
            break;
        case UI_ICON_FLOAT: {
            float front = fabsf(ic_sd_rbox(x, y, 1.5f, -1.2f, 4.2f, 3.8f, 0.9f)) - 0.55f;
            float fbar  = ic_sd_rbox(x, y, 1.5f, -3.8f, 3.8f, 1.0f, 0.2f);
            float back  = fabsf(ic_sd_rbox(x, y, -1.5f, 1.5f, 4.0f, 3.5f, 0.9f)) - 0.50f;
            if (ic_sd_rbox(x, y, 1.5f, -1.2f, 3.6f, 3.2f, 0.5f) > 0.0f && back <= 0.0f) tint = 0.65f;
            d = ic_min(front, fbar);
            break;
        }
        case UI_ICON_DOCK: {
            float outer = fabsf(ic_sd_rbox(x, y, 0.0f, 0.0f, 6.0f, 5.0f, 1.1f)) - 0.58f;
            float bar   = ic_sd_seg(x, y, -5.6f, -2.2f, 5.6f, -2.2f, 0.50f);
            float arr   = ic_min(ic_sd_seg(x, y, 0.0f, 3.4f, 0.0f, -0.4f, 0.62f),
                          ic_min(ic_sd_seg(x, y, -2.2f, 1.5f, 0.0f, -0.4f, 0.62f),
                                 ic_sd_seg(x, y,  2.2f, 1.5f, 0.0f, -0.4f, 0.62f)));
            d = ic_min(outer, ic_min(bar, arr));
            if (ic_sd_rbox(x, y, 0.0f, -3.6f, 5.4f, 1.1f, 0.2f) <= 0.0f) tint = 0.30f;
            break;
        }
        default:
            return 0.0f;
    }
    return d <= 0.0f ? 1.0f : tint;
}

/* Evaluate coverage [0..1] for media / utility icons (IDs 13..28). */
static float icon_sample_media(i32 id, float x, float y) {
    float d = 100.0f;
    float tint = 0.0f;
    const float sr = 0.70f;
    switch (id) {
        case UI_ICON_PLAY:
            d = ic_sd_tri(x, y, -3.2f, -4.8f, 5.0f, 0.0f, -3.2f, 4.8f, 0.55f);
            break;
        case UI_ICON_PAUSE:
            d = ic_min(ic_sd_rbox(x, y, -2.8f, 0.0f, 1.45f, 4.8f, 0.65f),
                       ic_sd_rbox(x, y,  2.8f, 0.0f, 1.45f, 4.8f, 0.65f));
            break;
        case UI_ICON_SKIP_PREV: {
            float bar = ic_sd_rbox(x, y, -4.4f, 0.0f, 0.95f, 4.6f, 0.45f);
            float tri = ic_sd_tri(x, y, -2.0f, 0.0f, 4.8f, -4.4f, 4.8f, 4.4f, 0.45f);
            d = ic_min(bar, tri);
            break;
        }
        case UI_ICON_SKIP_NEXT: {
            float tri = ic_sd_tri(x, y, -4.8f, -4.4f, 2.0f, 0.0f, -4.8f, 4.4f, 0.45f);
            float bar = ic_sd_rbox(x, y, 4.4f, 0.0f, 0.95f, 4.6f, 0.45f);
            d = ic_min(tri, bar);
            break;
        }
        case UI_ICON_VOLUME:
        case UI_ICON_VOLUME_MUTE: {
            float body = ic_sd_rbox(x, y, -4.6f, 0.0f, 1.6f, 2.2f, 0.5f);
            float cone = ic_min(ic_sd_tri(x, y, -3.6f, -2.0f, 0.5f, -4.8f, 0.5f, 4.8f, 0.35f),
                                ic_sd_tri(x, y, -3.6f, -2.0f, 0.5f,  4.8f, -3.6f, 2.0f, 0.35f));
            d = ic_min(body, cone);
            if (id == UI_ICON_VOLUME) {
                float w1 = ic_sd_arc(x, y, 0.4f, 0.0f, 3.0f, -0.78f, 0.78f, 0.65f);
                float w2 = ic_sd_arc(x, y, 0.4f, 0.0f, 5.4f, -0.82f, 0.82f, 0.65f);
                d = ic_min(d, ic_min(w1, w2));
            } else {
                float x1 = ic_sd_seg(x, y, 2.5f, -2.4f, 6.3f, 2.4f, 0.72f);
                float x2 = ic_sd_seg(x, y, 6.3f, -2.4f, 2.5f, 2.4f, 0.72f);
                d = ic_min(d, ic_min(x1, x2));
            }
            break;
        }
        case UI_ICON_REPEAT:
        case UI_ICON_REPEAT_ONE: {
            float top = ic_min(ic_sd_seg(x, y, -3.6f, -3.3f, 4.0f, -3.3f, sr),
                        ic_min(ic_sd_arc(x, y, -3.6f, -1.7f, 1.6f, -3.14159f, -1.5708f, sr),
                               ic_sd_seg(x, y, -5.2f, -1.7f, -5.2f, -0.5f, sr)));
            float a1  = ic_min(ic_sd_seg(x, y, 2.0f, -5.3f, 4.4f, -3.3f, sr),
                               ic_sd_seg(x, y, 2.0f, -1.3f, 4.4f, -3.3f, sr));
            float bot = ic_min(ic_sd_seg(x, y, 3.6f, 3.3f, -4.0f, 3.3f, sr),
                        ic_min(ic_sd_arc(x, y, 3.6f, 1.7f, 1.6f, 0.0f, 1.5708f, sr),
                               ic_sd_seg(x, y, 5.2f, 1.7f, 5.2f, 0.5f, sr)));
            float a2  = ic_min(ic_sd_seg(x, y, -2.0f, 1.3f, -4.4f, 3.3f, sr),
                               ic_sd_seg(x, y, -2.0f, 5.3f, -4.4f, 3.3f, sr));
            d = ic_min(ic_min(top, a1), ic_min(bot, a2));
            if (id == UI_ICON_REPEAT_ONE) {
                d = ic_min(d, ic_sd_seg(x, y, 0.0f, -1.6f, 0.0f, 1.6f, 0.72f));
            }
            break;
        }
        case UI_ICON_SHUFFLE: {
            float p1 = ic_min(ic_sd_seg(x, y, -5.6f,  3.3f, -2.4f,  3.3f, sr),
                       ic_min(ic_sd_seg(x, y, -2.4f,  3.3f,  2.0f, -3.3f, sr),
                              ic_sd_seg(x, y,  2.0f, -3.3f,  4.8f, -3.3f, sr)));
            float h1 = ic_min(ic_sd_seg(x, y,  3.0f, -5.1f,  5.2f, -3.3f, sr),
                              ic_sd_seg(x, y,  3.0f, -1.5f,  5.2f, -3.3f, sr));
            float p2 = ic_min(ic_sd_seg(x, y, -5.6f, -3.3f, -2.4f, -3.3f, sr),
                       ic_min(ic_sd_seg(x, y, -2.4f, -3.3f,  2.0f,  3.3f, sr),
                              ic_sd_seg(x, y,  2.0f,  3.3f,  4.8f,  3.3f, sr)));
            float h2 = ic_min(ic_sd_seg(x, y,  3.0f,  1.5f,  5.2f,  3.3f, sr),
                              ic_sd_seg(x, y,  3.0f,  5.1f,  5.2f,  3.3f, sr));
            d = ic_min(ic_min(p1, h1), ic_min(p2, h2));
            break;
        }
        case UI_ICON_FOLDER: {
            float top1 = ic_sd_seg(x, y, -5.8f, -4.4f, -1.6f, -4.4f, 0.65f);
            float diag = ic_sd_seg(x, y, -1.6f, -4.4f,  0.0f, -2.7f, 0.65f);
            float top2 = ic_sd_seg(x, y,  0.0f, -2.7f,  5.8f, -2.7f, 0.65f);
            float rght = ic_sd_seg(x, y,  5.8f, -2.7f,  5.8f,  4.6f, 0.65f);
            float bot  = ic_sd_seg(x, y,  5.8f,  4.6f, -5.8f,  4.6f, 0.65f);
            float left = ic_sd_seg(x, y, -5.8f,  4.6f, -5.8f, -4.4f, 0.65f);
            d = ic_min(ic_min(top1, diag), ic_min(ic_min(top2, rght), ic_min(bot, left)));
            if (ic_sd_rbox(x, y, 0.0f, 1.0f, 5.2f, 3.0f, 0.4f) <= 0.0f) tint = 0.22f;
            break;
        }
        case UI_ICON_REFRESH: {
            float arc = ic_sd_arc(x, y, 0.0f, 0.0f, 4.6f, -0.35f, 4.55f, sr);
            float ax = cosf(-0.35f) * 4.6f, ay = sinf(-0.35f) * 4.6f;
            float h1 = ic_sd_seg(x, y, ax - 3.0f, ay - 0.5f, ax + 0.3f, ay + 0.3f, sr);
            float h2 = ic_sd_seg(x, y, ax + 0.2f, ay - 3.0f, ax + 0.3f, ay + 0.3f, sr);
            d = ic_min(arc, ic_min(h1, h2));
            break;
        }
        case UI_ICON_SEARCH: {
            float ring = fabsf(ic_sd_circle(x, y, -1.3f, -1.3f, 3.8f)) - 0.68f;
            float stem = ic_sd_seg(x, y, 1.6f, 1.6f, 5.3f, 5.3f, 0.80f);
            d = ic_min(ring, stem);
            break;
        }
        case UI_ICON_CROP_IN: {
            float b1 = ic_sd_seg(x, y, -3.6f, -4.6f, -3.6f,  4.6f, 0.74f);
            float b2 = ic_sd_seg(x, y, -3.6f, -4.6f,  0.2f, -4.6f, 0.68f);
            float b3 = ic_sd_seg(x, y, -3.6f,  4.6f,  0.2f,  4.6f, 0.68f);
            float a0 = ic_sd_seg(x, y,  0.0f,  0.0f,  4.4f,  0.0f, 0.68f);
            float a1 = ic_sd_seg(x, y,  2.2f, -2.2f,  4.6f,  0.0f, 0.68f);
            float a2 = ic_sd_seg(x, y,  2.2f,  2.2f,  4.6f,  0.0f, 0.68f);
            d = ic_min(ic_min(b1, ic_min(b2, b3)), ic_min(a0, ic_min(a1, a2)));
            break;
        }
        case UI_ICON_CROP_OUT: {
            float b1 = ic_sd_seg(x, y,  3.6f, -4.6f,  3.6f,  4.6f, 0.74f);
            float b2 = ic_sd_seg(x, y, -0.2f, -4.6f,  3.6f, -4.6f, 0.68f);
            float b3 = ic_sd_seg(x, y, -0.2f,  4.6f,  3.6f,  4.6f, 0.68f);
            float a0 = ic_sd_seg(x, y, -4.4f,  0.0f,  0.0f,  0.0f, 0.68f);
            float a1 = ic_sd_seg(x, y, -2.2f, -2.2f, -4.6f,  0.0f, 0.68f);
            float a2 = ic_sd_seg(x, y, -2.2f,  2.2f, -4.6f,  0.0f, 0.68f);
            d = ic_min(ic_min(b1, ic_min(b2, b3)), ic_min(a0, ic_min(a1, a2)));
            break;
        }
        case UI_ICON_COMMAND: {
            float c1 = ic_sd_seg(x, y, -5.0f, -3.2f, -1.2f, 0.0f, 0.75f);
            float c2 = ic_sd_seg(x, y, -1.2f,  0.0f, -5.0f, 3.2f, 0.75f);
            float u1 = ic_sd_seg(x, y,  0.6f,  3.2f,  5.2f, 3.2f, 0.75f);
            d = ic_min(ic_min(c1, c2), u1);
            break;
        }
        case UI_ICON_ARROW_RIGHT: {
            float a0 = ic_sd_seg(x, y, -4.2f,  0.0f, 3.8f, 0.0f, 0.68f);
            float a1 = ic_sd_seg(x, y,  1.2f, -2.9f, 4.2f, 0.0f, 0.68f);
            float a2 = ic_sd_seg(x, y,  1.2f,  2.9f, 4.2f, 0.0f, 0.68f);
            d = ic_min(a0, ic_min(a1, a2));
            break;
        }
        case UI_ICON_PIN_UP: {
            /* Centered at x=+0.5 (exact pixel center of col 10) so a 1px vertical needle
             * at screen x = r.x + 10 aligns bit-for-bit symmetrically with the sharp apex. */
            float cx = 0.5f;
            float body = ic_sd_circle(x, y, cx, 2.6f, 4.0f);
            float tip  = ic_sd_tri(x, y, cx, -6.2f, cx - 3.56f, 0.78f, cx + 3.56f, 0.78f, 0.0f);
            d = ic_min(body, tip);
            break;
        }
        default:
            return 0.0f;
    }
    return d <= 0.0f ? 1.0f : tint;
}

/* Rasterize the full RGBA8 icon atlas (ICON_ATLAS_W * ICON_ATLAS_H * 4 bytes, zeroed by caller). */
static void icon_atlas_render_rgba(unsigned char *rgba) {
    const float half_cell = (float)ICON_CELL_PX * 0.5f;
    static const float OFF[4] = { 0.125f, 0.375f, 0.625f, 0.875f };

    for (i32 id = 1; id < ICON_ATLAS_SLOTS; ++id) {
        int col = id % ICON_ATLAS_COLS;
        int row = id / ICON_ATLAS_COLS;
        int ox = col * ICON_PITCH_PX + ICON_PAD_PX;
        int oy = row * ICON_PITCH_PX + ICON_PAD_PX;
        for (int py = 0; py < ICON_CELL_PX; ++py) {
            for (int px = 0; px < ICON_CELL_PX; ++px) {
                float sum = 0.0f;
                for (int sy = 0; sy < 4; ++sy) {
                    float fy = (float)py + OFF[sy] - half_cell;
                    for (int sx = 0; sx < 4; ++sx) {
                        float fx = (float)px + OFF[sx] - half_cell;
                        sum += (id <= UI_ICON_DOCK) ? icon_sample_ui(id, fx, fy)
                                                    : icon_sample_media(id, fx, fy);
                    }
                }
                float cov = sum * (1.0f / 16.0f);
                if (cov > 0.001f) {
                    /* Match FreeType dark-UI gamma compensation for consistent stroke weight. */
                    float gc = powf(ic_clamp(cov, 0.0f, 1.0f), 1.0f / 1.35f);
                    int a = (int)(gc * 255.0f + 0.5f);
                    if (a > 255) a = 255;
                    usize idx = ((usize)(oy + py) * ICON_ATLAS_W + (usize)(ox + px)) * 4u;
                    rgba[idx + 0] = 255;
                    rgba[idx + 1] = 255;
                    rgba[idx + 2] = 255;
                    rgba[idx + 3] = (unsigned char)a;
                }
            }
        }
    }
}

#ifndef FASTC_ICONS_NO_GL
static void icon_atlas_init(void) {
    if (g_headless || g_icon_atlas_tex) return;
    unsigned char *rgba = (unsigned char *)os_mem_calloc((usize)ICON_ATLAS_W * ICON_ATLAS_H, 4u);
    if (!rgba) return;
    icon_atlas_render_rgba(rgba);

    glGenTextures(1, &g_icon_atlas_tex);
    glBindTexture(GL_TEXTURE_2D, g_icon_atlas_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ICON_ATLAS_W, ICON_ATLAS_H, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    os_mem_free(rgba);
}

static void icon_atlas_shutdown(void) {
    if (g_icon_atlas_tex) {
        glDeleteTextures(1, &g_icon_atlas_tex);
        g_icon_atlas_tex = 0;
    }
}

static void gl_draw_ui_icon(i32 icon_id, DrawRect r, DrawColor c) {
    if (icon_id <= UI_ICON_NONE || icon_id >= ICON_ATLAS_SLOTS || !g_icon_atlas_tex) return;
    int col = icon_id % ICON_ATLAS_COLS;
    int row = icon_id / ICON_ATLAS_COLS;
    int ox = col * ICON_PITCH_PX + ICON_PAD_PX;
    int oy = row * ICON_PITCH_PX + ICON_PAD_PX;

    float s0 = (float)ox / (float)ICON_ATLAS_W;
    float t0 = (float)oy / (float)ICON_ATLAS_H;
    float s1 = (float)(ox + ICON_CELL_PX) / (float)ICON_ATLAS_W;
    float t1 = (float)(oy + ICON_CELL_PX) / (float)ICON_ATLAS_H;

    float x0 = floorf((float)r.x + ((float)r.w - (float)ICON_CELL_PX) * 0.5f + 0.5f);
    float y0 = floorf((float)r.y + ((float)r.h - (float)ICON_CELL_PX) * 0.5f + 0.5f);
    float x1 = x0 + (float)ICON_CELL_PX;
    float y1 = y0 + (float)ICON_CELL_PX;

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
