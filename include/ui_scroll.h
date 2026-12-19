#ifndef FASTC_UI_SCROLL_H
#define FASTC_UI_SCROLL_H

/* Shared Interactive Vertical Scrollbar Helper.
 * Draws a crisp theme-integrated scrollbar track + thumb when content overflows,
 * with exact thumb grab-offset dragging and click-on-track jumping. */

#include "fastc.h"

typedef struct {
    i32 top;
    i32 size;
    b32 hot;
    b32 dragging;
    b32 visible;
} UIScrollThumb;

/* Update row-based scroll state for a vertical scrollbar covering [bar_x, bar_x + bar_w)
 * x [bar_y, bar_y + bar_h). Uses caller-owned drag_mode / drag_id / drag_grab so dragging
 * integrates cleanly with any app's unified drag state machine. */
static inline UIScrollThumb ui_scrollbar_update_rows(const App *app,
                                              i32 bar_x, i32 bar_y, i32 bar_w, i32 bar_h,
                                              i32 total_rows, i32 vis_rows,
                                              i32 *scroll_row,
                                              b32 can_interact,
                                              i32 *drag_mode, i32 drag_id, i32 *drag_grab) {
    UIScrollThumb t;
    MemoryZero(&t, sizeof(t));
    if (!app || !scroll_row || bar_w <= 0 || bar_h <= 0 || vis_rows <= 0) return t;

    i32 max_scroll = Max(0, total_rows - vis_rows);
    *scroll_row = Clamp(0, *scroll_row, max_scroll);
    if (max_scroll <= 0) {
        if (drag_mode && *drag_mode == drag_id) *drag_mode = 0;
        return t;
    }

    t.visible = 1;
    i32 raw_size = (i32)((f32)bar_h * (f32)vis_rows / (f32)Max(1, total_rows) + 0.5f);
    t.size = Min(bar_h, Max(24, raw_size));
    i32 travel = Max(0, bar_h - t.size);
    t.top = (travel > 0) ? (i32)((f32)travel * (f32)(*scroll_row) / (f32)max_scroll + 0.5f) : 0;

    f32 mx = app->input.mouse_x;
    f32 my = app->input.mouse_y;
    i32 ly = (i32)my - bar_y;
    b32 over = can_interact &&
               mx >= (f32)bar_x && mx < (f32)(bar_x + bar_w) &&
               my >= (f32)bar_y && my < (f32)(bar_y + bar_h);

    if (over && drag_mode && *drag_mode == 0 && travel > 0 &&
        mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        *drag_mode = drag_id;
        if (drag_grab) {
            *drag_grab = (ly >= t.top && ly < t.top + t.size) ? (ly - t.top) : (t.size / 2);
        }
    }

    if (drag_mode && *drag_mode == drag_id && travel > 0 &&
        mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT)) {
        i32 grab = drag_grab ? *drag_grab : (t.size / 2);
        i32 pos = Clamp(0, ly - grab, travel);
        *scroll_row = Clamp(0, (i32)((f32)pos * (f32)max_scroll / (f32)travel + 0.5f), max_scroll);
        t.top = (i32)((f32)travel * (f32)(*scroll_row) / (f32)max_scroll + 0.5f);
        t.dragging = 1;
    }

    t.hot = over || t.dragging;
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
