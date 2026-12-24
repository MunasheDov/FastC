#ifndef FASTC_UI_SCROLL_H
#define FASTC_UI_SCROLL_H

/* Shared Interactive Vertical Scrollbar & Smooth Sub-Pixel Scroll Controller.
 * Draws a crisp theme-integrated scrollbar track + thumb when content overflows,
 * with exact thumb grab-offset dragging, click-on-track jumping, and framerate-
 * independent exponential smooth scrolling (returns 0 once settled for 0% idle CPU). */

#include "fastc.h"

typedef struct {
    i32 top;
    i32 size;
    b32 hot;
    b32 dragging;
    b32 visible;
} UIScrollThumb;

/* Advance smooth pixel scroll position toward target_px using a framerate-independent
 * 2nd-order Pade approximation of 1 - exp(-22 * dt). Returns 1 while animating, 0 when settled. */
static inline b32 ui_scroll_smooth_step(f32 *cur_px, f32 *target_px, f32 max_px, f32 dt) {
    if (!cur_px || !target_px) return 0;
    f32 lim = Max(0.0f, max_px);
    *target_px = Clamp(0.0f, *target_px, lim);
    *cur_px = Clamp(0.0f, *cur_px, lim);
    f32 diff = *target_px - *cur_px;
    if (diff > -0.35f && diff < 0.35f) {
        *cur_px = *target_px;
        return 0;
    }
    f32 step_dt = Clamp(0.001f, dt > 0.0f ? dt : 0.016667f, 0.05f);
    f32 k = step_dt * 22.0f;
    f32 alpha = Clamp(0.0f, 1.0f - 1.0f / (1.0f + k + 0.5f * k * k), 1.0f);
    f32 prev_px = *cur_px;
    f32 next_px = prev_px + diff * alpha;
    if (next_px == prev_px) {
        *cur_px = *target_px;
        return 0;
    }
    *cur_px = next_px;
    f32 rem = *target_px - *cur_px;
    if (rem > -0.35f && rem < 0.35f) {
        *cur_px = *target_px;
        return 0;
    }
    return 1;
}

/* Jump target_px to dest_px while capping the glide distance to max_glide_px so large
 * Home/End jumps stay snappy and never traverse uncached virtualized windows. */
static inline void ui_scroll_jump_smooth(f32 *cur_px, f32 *target_px,
                                         f32 dest_px, f32 max_px, f32 max_glide_px) {
    if (!cur_px || !target_px) return;
    f32 lim = Max(0.0f, max_px);
    f32 dst = Clamp(0.0f, dest_px, lim);
    *target_px = dst;
    if (max_glide_px > 0.0f) {
        f32 diff = dst - *cur_px;
        if (diff > max_glide_px) *cur_px = dst - max_glide_px;
        else if (diff < -max_glide_px) *cur_px = dst + max_glide_px;
    }
}

/* Continuous-pixel scrollbar update: thumb drag moves cur_px & target_px 1:1 with zero lag,
 * while smooth wheel/keyboard scrolling glides the thumb smoothly in lockstep with cur_px. */
static inline UIScrollThumb ui_scrollbar_update_px(const App *app,
                                                   i32 bar_x, i32 bar_y, i32 bar_w, i32 bar_h,
                                                   f32 content_px, f32 view_px,
                                                   f32 *cur_px, f32 *target_px,
                                                   b32 can_interact,
                                                   i32 *drag_mode, i32 drag_id, i32 *drag_grab) {
    UIScrollThumb t;
    MemoryZero(&t, sizeof(t));
    if (!app || !cur_px || !target_px || bar_w <= 0 || bar_h <= 0 || view_px <= 0.0f) return t;

    f32 max_px = Max(0.0f, content_px - view_px);
    *cur_px = Clamp(0.0f, *cur_px, max_px);
    *target_px = Clamp(0.0f, *target_px, max_px);
    if (max_px <= 0.5f) {
        if (drag_mode && *drag_mode == drag_id) *drag_mode = 0;
        return t;
    }

    t.visible = 1;
    i32 raw_size = (i32)((f32)bar_h * view_px / Max(1.0f, content_px) + 0.5f);
    t.size = Min(bar_h, Max(24, raw_size));
    i32 travel = Max(0, bar_h - t.size);
    t.top = (travel > 0) ? (i32)((f32)travel * (*cur_px) / max_px + 0.5f) : 0;

    f32 mx = app->input.mouse_x;
    f32 my = app->input.mouse_y;
    i32 ly = (i32)my - bar_y;
    b32 over = can_interact &&
               mx >= (f32)bar_x && mx < (f32)(bar_x + bar_w) &&
               my >= (f32)bar_y && my < (f32)(bar_y + bar_h);

    if (over && drag_mode && *drag_mode == 0 && travel > 0 &&
        mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        *drag_mode = drag_id;
        b32 on_thumb = (ly >= t.top && ly < t.top + t.size) ? 1 : 0;
        i32 grab = on_thumb ? (ly - t.top) : (t.size / 2);
        if (drag_grab) *drag_grab = grab;
        if (!on_thumb) {
            i32 pos = Clamp(0, ly - grab, travel);
            f32 px = Clamp(0.0f, (f32)pos * max_px / (f32)travel, max_px);
            *cur_px = px;
            *target_px = px;
            t.top = (i32)((f32)travel * px / max_px + 0.5f);
        }
    }

    if (drag_mode && *drag_mode == drag_id) {
        if (travel > 0 && mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT)) {
            i32 grab = drag_grab ? *drag_grab : (t.size / 2);
            i32 pos = Clamp(0, ly - grab, travel);
            f32 px = Clamp(0.0f, (f32)pos * max_px / (f32)travel, max_px);
            *cur_px = px;
            *target_px = px;
            t.top = (i32)((f32)travel * px / max_px + 0.5f);
            t.dragging = 1;
        } else if (!mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT)) {
            *drag_mode = 0;
        }
    }

    t.hot = over || t.dragging;
    return t;
}

/* Update row-based scroll state for a vertical scrollbar covering [bar_x, bar_x + bar_w)
 * x [bar_y, bar_y + bar_h). Uses caller-owned drag_mode / drag_id / drag_grab so dragging
 * integrates cleanly with any app's unified drag state machine. */
static inline UIScrollThumb ui_scrollbar_update_rows(const App *app,
                                                     i32 bar_x, i32 bar_y, i32 bar_w, i32 bar_h,
                                                     i32 total_rows, i32 vis_rows,
                                                     i32 *scroll_row,
                                                     b32 can_interact,
                                                     i32 *drag_mode, i32 drag_id, i32 *drag_grab) {
    if (!scroll_row) {
        UIScrollThumb z;
        MemoryZero(&z, sizeof(z));
        return z;
    }
    f32 cur = (f32)(*scroll_row);
    f32 tgt = cur;
    UIScrollThumb t = ui_scrollbar_update_px(app, bar_x, bar_y, bar_w, bar_h,
                                             (f32)total_rows, (f32)vis_rows,
                                             &cur, &tgt, can_interact,
                                             drag_mode, drag_id, drag_grab);
    *scroll_row = (i32)(cur + 0.5f);
    return t;
}

/* Draw a vertical scrollbar track + thumb inside the current parent row/container. */
static inline void ui_scrollbar_draw(App *app, const char *key, i32 width, i32 height, UIScrollThumb t) {
    if (!app || !t.visible) return;
    const UITheme *th = ui_theme();
    char tk[48], bk[48], mk[48];
    cstr_fmt(tk, sizeof(tk), "%s_tr", key);
    cstr_fmt(bk, sizeof(bk), "%s_sp", key);
    cstr_fmt(mk, sizeof(mk), "%s_th", key);

    UIWidget *track = ui_column(app, tk);
    track->width = ui_px((f32)width);
    track->height = (height > 0) ? ui_px((f32)height) : ui_fill();
    track->padding = 2.0f;
    track->gap = 0.0f;
    track->flags |= UI_DRAW_BACKGROUND;
    track->background = th->sunken_bg;
    track->border = th->border;
    ui_begin(app, track);
    if (t.top > 0) {
        UIWidget *sp = ui_column(app, bk);
        sp->width = ui_fill();
        sp->height = ui_px((f32)t.top);
    }
    UIWidget *thumb = ui_column(app, mk);
    thumb->width = ui_fill();
    thumb->height = ui_px((f32)Max(16, t.size - 4));
    thumb->flags |= UI_DRAW_BACKGROUND;
    thumb->background = t.dragging ? th->focus_border
                      : t.hot      ? draw_color(114, 128, 150, 255)
                                   : draw_color(72, 82, 98, 255);
    thumb->radius = 3.0f;
    ui_end(app);
}

#endif /* FASTC_UI_SCROLL_H */
