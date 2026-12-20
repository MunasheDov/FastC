#include "widget_helpers.h"

/* --- Interactive Splitters & Column Resize Dividers --- */

typedef struct {
    b32 hot;
    b32 dragging;
} UISplitterDraw;

static void uiw_splitter_draw(App *app, DrawRect bounds, void *data) {
    const UISplitterDraw *sd = (const UISplitterDraw *)data;
    const UITheme *th = ui_theme();
    if (!sd || bounds.w <= 0 || bounds.h <= 0) return;
    f32 lw = (sd->dragging || sd->hot) ? 2.0f : 1.0f;
    f32 lx = (f32)bounds.x + ((f32)bounds.w - lw) * 0.5f;
    DrawColor col = sd->dragging ? th->accent_fill
                  : sd->hot      ? th->border_hot
                                 : th->seam;
    app_rect(app, lx, (f32)bounds.y, lw, (f32)bounds.h, col);
}

static b32 uiw_resize_handle_update(App *app, const char *key, f32 *val,
                                    f32 lo, f32 hi, f32 default_val, f32 scale,
                                    i32 *drag_mode, i32 drag_id) {
    if (!app || !val) return 0;
    f32 min_v = Min(lo, hi);
    f32 max_v = Max(lo, hi);
    f32 def_v = Clamp(min_v, default_val, max_v);
    *val = Clamp(min_v, *val, max_v);

    UIWidget *w = ui_box(app, key ? key : "split_v", UI_INTERACTIVE);
    if (!w) return 0;
    w->width = ui_px(6.0f);
    w->height = ui_fill();
    w->padding = 0.0f;
    w->gap = 0.0f;

    UISignal sig = ui_signal(app, w);
    b32 changed = 0;
    b32 dragging = 0;

    if (sig.double_clicked) {
        if (*val != def_v) {
            undo_push(app, val, sizeof(*val));
            *val = def_v;
            undo_commit(app);
            changed = 1;
        }
        if (drag_mode && *drag_mode == drag_id) {
            *drag_mode = 0;
        }
    } else if (drag_mode) {
        if (sig.pressed && *drag_mode == 0) {
            *drag_mode = drag_id;
            undo_push(app, val, sizeof(*val));
        }
        if (*drag_mode == drag_id) {
            if (mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT)) {
                dragging = 1;
                if (app->input.mouse_dx != 0.0f && scale != 0.0f) {
                    f32 next = Clamp(min_v, *val + app->input.mouse_dx * scale, max_v);
                    if (next != *val) {
                        *val = next;
                        changed = 1;
                    }
                }
            } else {
                *drag_mode = 0;
                undo_commit(app);
            }
        }
    } else {
        if (sig.pressed) {
            undo_push(app, val, sizeof(*val));
        }
        if (sig.held) {
            dragging = 1;
            if (app->input.mouse_dx != 0.0f && scale != 0.0f) {
                f32 next = Clamp(min_v, *val + app->input.mouse_dx * scale, max_v);
                if (next != *val) {
                    *val = next;
                    changed = 1;
                }
            }
        } else if (mouse_button_went_up(&app->input, MOUSE_BUTTON_LEFT)) {
            undo_commit(app);
        }
    }

    if (sig.hovered || dragging) {
        ui_set_cursor(app, UI_CURSOR_RESIZE_EW);
    }

    UISplitterDraw sd;
    sd.hot = sig.hovered;
    sd.dragging = dragging;
    ui_custom_draw(app, w, uiw_splitter_draw, &sd, sizeof(sd));
    return changed;
}

b32 ui_splitter_v(App *app, const char *key, f32 *ratio,
                  f32 min_ratio, f32 max_ratio, f32 total_px,
                  f32 default_ratio, i32 *drag_mode, i32 drag_id) {
    f32 scale = (total_px > 1.0f) ? (1.0f / total_px) : 0.0f;
    return uiw_resize_handle_update(app, key ? key : "splitter_v", ratio,
                                    min_ratio, max_ratio, default_ratio,
                                    scale, drag_mode, drag_id);
}

b32 ui_col_divider(App *app, const char *key, f32 *col_w,
                   f32 min_w, f32 max_w, f32 default_w,
                   b32 invert_dx, i32 *drag_mode, i32 drag_id) {
    f32 scale = invert_dx ? -1.0f : 1.0f;
    return uiw_resize_handle_update(app, key ? key : "col_div", col_w,
                                    min_w, max_w, default_w,
                                    scale, drag_mode, drag_id);
}
