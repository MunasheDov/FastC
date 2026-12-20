#include "widget_helpers.h"

/* --- Virtualized Smooth-Scroll List Controller --- */

void ui_vlist_ensure_visible(UIVListState *st, i32 row,
                             i32 total_rows, i32 row_h, f32 view_h) {
    if (!st || total_rows <= 0 || row_h <= 0 || view_h <= 0.0f) return;
    i32 r = Clamp(0, row, total_rows - 1);
    f32 max_px = Max(0.0f, (f32)total_rows * (f32)row_h - view_h);
    f32 r_top = (f32)(r * row_h);
    f32 r_bot = r_top + (f32)row_h;
    if (r_top < st->target_px) {
        ui_scroll_jump_smooth(&st->scroll_px, &st->target_px, r_top, max_px, view_h * 2.0f);
    } else if (r_bot > st->target_px + view_h) {
        ui_scroll_jump_smooth(&st->scroll_px, &st->target_px, r_bot - view_h, max_px, view_h * 2.0f);
    }
}

UIVListResult ui_vlist_update(App *app, UIVListState *st,
                              i32 total_rows, i32 row_h, f32 view_h,
                              DrawRect list_rect, i32 bar_w,
                              b32 can_interact, b32 allow_keys,
                              i32 *drag_mode, i32 drag_id) {
    UIVListResult res;
    MemoryZero(&res, sizeof(res));
    if (!app || !st) return res;

    i32 rh = Max(1, row_h);
    i32 n = Max(0, total_rows);
    f32 view_px = Max(0.0f, view_h);
    f32 content_px = (f32)n * (f32)rh;
    f32 max_px = Max(0.0f, content_px - view_px);
    res.max_scroll_px = max_px;
    res.vis_rows = (view_px > 0.0f) ? Max(1, (i32)(view_px / (f32)rh)) : 0;

    if (n <= 0) {
        st->scroll_px = 0.0f;
        st->target_px = 0.0f;
        st->selected = -1;
        return res;
    }

    st->scroll_px = Clamp(0.0f, st->scroll_px, max_px);
    st->target_px = Clamp(0.0f, st->target_px, max_px);
    if (st->selected >= n) st->selected = n - 1;
    if (st->selected < -1) st->selected = -1;

    if (can_interact && app->input.wheel_y != 0.0f &&
        uiw_rect_contains(list_rect, app->input.mouse_x, app->input.mouse_y) &&
        !(ui_hover_is_slider(app) && !ui_scroll_wheel_locked(app))) {
        f32 lines = get_scroll_lines(&app->input, Max(1, res.vis_rows));
        st->target_px = Clamp(0.0f, st->target_px - app->input.wheel_y * lines * (f32)rh, max_px);
        app->input.wheel_y = 0.0f;
        ui_scroll_claim_wheel(app);
    }

    if (can_interact && allow_keys && !ui_has_text_focus(app)) {
        i32 cur = st->selected;
        i32 next = cur;
        i32 page = Max(1, res.vis_rows - 1);
        if (key_went_down(&app->input, KEY_DOWN) || key_repeat(&app->input, KEY_DOWN)) {
            next = (cur < 0) ? 0 : Clamp(0, cur + 1, n - 1);
        } else if (key_went_down(&app->input, KEY_UP) || key_repeat(&app->input, KEY_UP)) {
            next = (cur < 0) ? 0 : Clamp(0, cur - 1, n - 1);
        } else if (key_went_down(&app->input, KEY_HOME)) {
            next = 0;
        } else if (key_went_down(&app->input, KEY_END)) {
            next = n - 1;
        } else if (key_went_down(&app->input, KEY_PAGEDOWN) || key_repeat(&app->input, KEY_PAGEDOWN)) {
            next = (cur < 0) ? 0 : Clamp(0, cur + page, n - 1);
        } else if (key_went_down(&app->input, KEY_PAGEUP) || key_repeat(&app->input, KEY_PAGEUP)) {
            next = (cur < 0) ? 0 : Clamp(0, cur - page, n - 1);
        }
        if (next != cur) {
            st->selected = next;
            res.selection_changed = 1;
            ui_vlist_ensure_visible(st, next, n, rh, view_px);
        }
    }

    if (bar_w > 0 && list_rect.w > bar_w && list_rect.h > 0) {
        i32 bar_x = list_rect.x + list_rect.w - bar_w;
        res.thumb = ui_scrollbar_update_px(app, bar_x, list_rect.y, bar_w, list_rect.h,
                                           content_px, view_px,
                                           &st->scroll_px, &st->target_px,
                                           can_interact, drag_mode, drag_id, &st->drag_grab);
    }

    if (!res.thumb.dragging) {
        res.animating = ui_scroll_smooth_step(&st->scroll_px, &st->target_px,
                                              max_px, app->input.dt);
    }

    res.first_row = Clamp(0, (i32)(st->scroll_px / (f32)rh), n - 1);
    res.scroll_offset_px = (i32)(st->scroll_px - (f32)(res.first_row * rh));
    i32 span = (i32)((view_px + (f32)res.scroll_offset_px + (f32)rh - 1.0f) / (f32)rh) + 1;
    res.end_row = Clamp(res.first_row, res.first_row + Max(1, span), n);
    return res;
}
