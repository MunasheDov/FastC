#include "fastc_widgets.h"

/* --- Internal Helpers --- */

typedef struct {
    b32 *open_flag;
    UIWidget *scrim;
    UIWidget *card;
} UIModalFrame;

static UIModalFrame g_modal_stack[FASTC_MODAL_MAX_DEPTH];
static i32 g_modal_depth = 0;

typedef struct {
    const App *app;
    u64 key_hash;
    DrawRect bounds;
} UIScrubberBoundsSlot;

#define UIW_SCRUBBER_CACHE_CAP 16
static UIScrubberBoundsSlot g_scrubber_cache[UIW_SCRUBBER_CACHE_CAP];
static i32 g_scrubber_cache_next = 0;

static u64 uiw_hash_key(const char *s) {
    u64 h = 14695981039346656037ULL;
    if (!s) return h;
    for (const u8 *p = (const u8 *)s; *p; p++) {
        h ^= (u64)(*p);
        h *= 1099511628211ULL;
    }
    return h;
}

static void uiw_subkey(char *dst, usize cap, const char *base, const char *suffix) {
    StrBuf sb = sb_from_buf(dst, (u64)cap);
    sb_cstr(&sb, (base && base[0]) ? base : "w");
    sb_cstr(&sb, suffix ? suffix : "");
}

static void uiw_subkey_idx(char *dst, usize cap, const char *base, const char *suffix, i32 idx) {
    StrBuf sb = sb_from_buf(dst, (u64)cap);
    sb_cstr(&sb, (base && base[0]) ? base : "w");
    sb_cstr(&sb, suffix ? suffix : "");
    sb_s64(&sb, (i64)idx);
}

static b32 uiw_rect_contains(DrawRect r, f32 x, f32 y) {
    return x >= (f32)r.x && x < (f32)(r.x + r.w) &&
           y >= (f32)r.y && y < (f32)(r.y + r.h);
}

static void uiw_clear_key_down(App *app, i32 key) {
    if (!app || key <= 0 || key >= 128) return;
    app->input.keys_went_down[key >> 5] &= ~(1u << (key & 31));
}

static DrawRect uiw_scrubber_lookup_bounds(const App *app, u64 key_hash) {
    for (i32 i = 0; i < UIW_SCRUBBER_CACHE_CAP; i++) {
        if (g_scrubber_cache[i].app == app && g_scrubber_cache[i].key_hash == key_hash) {
            return g_scrubber_cache[i].bounds;
        }
    }
    return draw_rect(0, 0, 0, 0);
}

static void uiw_scrubber_store_bounds(const App *app, u64 key_hash, DrawRect bounds) {
    for (i32 i = 0; i < UIW_SCRUBBER_CACHE_CAP; i++) {
        if (g_scrubber_cache[i].app == app && g_scrubber_cache[i].key_hash == key_hash) {
            g_scrubber_cache[i].bounds = bounds;
            return;
        }
    }
    i32 slot = g_scrubber_cache_next % UIW_SCRUBBER_CACHE_CAP;
    g_scrubber_cache_next = (slot + 1) % UIW_SCRUBBER_CACHE_CAP;
    g_scrubber_cache[slot].app = app;
    g_scrubber_cache[slot].key_hash = key_hash;
    g_scrubber_cache[slot].bounds = bounds;
}

/* --- Icon Buttons --- */

UIWidget *ui_icon_button(App *app, const char *key, i32 icon, UIRole role,
                         const char *tooltip) {
    if (!app) return NULL;
    UIWidget *w = ui_button(app, key ? key : "icon_btn", "");
    if (!w) return NULL;
    w->width = ui_px(26.0f);
    w->height = ui_px(26.0f);
    w->padding = 4.0f;
    w->icon = icon;
    ui_apply_role(w, role);
    w->flags |= UI_NO_TEXT | UI_ALIGN_CENTER;
    if (tooltip && tooltip[0]) {
        ui_tooltip(app, w, "%s", tooltip);
    }
    return w;
}

UIWidget *ui_icon_toggle_button(App *app, const char *key, i32 icon, b32 active,
                                const char *tooltip) {
    UIWidget *w = ui_icon_button(app, key, icon, UI_ROLE_QUIET, tooltip);
    if (!w) return NULL;
    if (active) {
        const UITheme *th = ui_theme();
        w->background = th->accent_subtle;
        w->bg_hot = th->row_selected;
        w->bg_active = th->chrome_active_bg;
        w->border = th->focus_border;
        w->border_hot = th->focus_border;
        w->color = th->text;
        w->color_hot = th->text;
    }
    return w;
}

/* --- 1px Tufte Hairline Separators --- */

UIWidget *ui_separator_v(App *app, const char *key, f32 height_px) {
    if (!app) return NULL;
    UIWidget *w = ui_column(app, key ? key : "sep_v");
    if (!w) return NULL;
    w->width = ui_px(1.0f);
    w->height = (height_px > 0.0f) ? ui_px(height_px) : ui_fill();
    w->padding = 0.0f;
    w->gap = 0.0f;
    w->flags |= UI_DRAW_BACKGROUND;
    w->background = ui_theme()->seam;
    return w;
}

UIWidget *ui_separator_h(App *app, const char *key) {
    if (!app) return NULL;
    UIWidget *w = ui_row(app, key ? key : "sep_h");
    if (!w) return NULL;
    w->width = ui_fill();
    w->height = ui_px(1.0f);
    w->padding = 0.0f;
    w->gap = 0.0f;
    w->flags |= UI_DRAW_BACKGROUND;
    w->background = ui_theme()->seam;
    return w;
}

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

/* --- Modal Dialogs --- */

b32 ui_modal_begin(App *app, const char *key, f32 width_px, f32 max_height_px,
                   const char *title, b32 *open_flag) {
    if (!app || !open_flag || !*open_flag) return 0;
    if (g_modal_depth >= FASTC_MODAL_MAX_DEPTH) return 0;

    const UITheme *th = ui_theme();
    const char *base = (key && key[0]) ? key : "modal";
    i32 sw = Max(0, app->input.screen_w);
    i32 sh = Max(0, app->input.screen_h);

    f32 cw = Min(width_px > 0.0f ? width_px : 460.0f,
                 Max(120.0f, (f32)sw - 32.0f));
    f32 ch = Min(max_height_px > 0.0f ? max_height_px : 360.0f,
                 Max(120.0f, (f32)sh - 32.0f));
    if (sw > 0 && cw > (f32)sw) cw = (f32)sw;
    if (sh > 0 && ch > (f32)sh) ch = (f32)sh;
    i32 cx = (i32)(((f32)sw - cw) * 0.5f);
    i32 cy = (i32)(((f32)sh - ch) * 0.5f);
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;

    char scrim_k[64];
    uiw_subkey(scrim_k, sizeof(scrim_k), base, "__scrim");
    UIWidget *scrim = ui_box(app, scrim_k,
                             UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_INTERACTIVE);
    if (!scrim) return 0;
    scrim->x = 0;
    scrim->y = 0;
    scrim->width = ui_px((f32)sw);
    scrim->height = ui_px((f32)sh);
    scrim->padding = 0.0f;
    scrim->gap = 0.0f;
    scrim->background = th->scrim;

    b32 ptr_in_card = (app->input.mouse_x >= (f32)cx && app->input.mouse_x < (f32)cx + cw &&
                       app->input.mouse_y >= (f32)cy && app->input.mouse_y < (f32)cy + ch) ? 1 : 0;
    if (ui_signal(app, scrim).clicked && !ptr_in_card) {
        *open_flag = 0;
        scrim->flags |= UI_DISABLED;
        scrim->flags &= ~(u32)UI_DRAW_BACKGROUND;
        scrim->width = ui_px(0.0f);
        scrim->height = ui_px(0.0f);
        return 0;
    }

    ui_begin(app, scrim);

    char card_k[64];
    uiw_subkey(card_k, sizeof(card_k), base, "__card");
    UIWidget *card = ui_box(app, card_k,
                            UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW);
    if (!card) {
        ui_end(app);
        return 0;
    }
    card->x = cx;
    card->y = cy;
    card->width = ui_px(cw);
    card->height = ui_px(ch);
    card->padding = 0.0f;
    card->gap = 0.0f;
    card->radius = 6.0f;
    card->background = th->popup_bg;
    card->border = th->popup_border;
    ui_begin(app, card);

    char hdr_k[64];
    uiw_subkey(hdr_k, sizeof(hdr_k), base, "__hdr");
    UIWidget *hdr = ui_row(app, hdr_k);
    hdr->width = ui_fill();
    hdr->height = ui_px(36.0f);
    hdr->pad_x = 12.0f;
    hdr->pad_y = 4.0f;
    hdr->gap = 8.0f;
    hdr->flags |= UI_DRAW_BACKGROUND;
    hdr->background = th->chrome_bg;
    ui_begin(app, hdr);

    char title_k[64];
    uiw_subkey(title_k, sizeof(title_k), base, "__title");
    UIWidget *tlbl = ui_label(app, title_k, "%s", (title && title[0]) ? title : "");
    tlbl->width = ui_fill();
    tlbl->height = ui_fill();
    tlbl->flags |= UI_BOLD | UI_ELLIPSIS | UI_ALIGN_LEFT;
    tlbl->color = th->text;

    char close_k[64];
    uiw_subkey(close_k, sizeof(close_k), base, "__close");
    UIWidget *close_btn = ui_icon_button(app, close_k, UI_ICON_CLOSE, UI_ROLE_QUIET, "Close (Esc)");
    if (close_btn) {
        close_btn->width = ui_px(26.0f);
        close_btn->height = ui_px(26.0f);
    }

    if (close_btn && ui_clicked(app, close_btn)) {
        *open_flag = 0;
        ui_end(app); /* hdr */
        ui_end(app); /* card */
        ui_end(app); /* scrim */
        scrim->flags |= UI_DISABLED;
        scrim->flags &= ~(u32)UI_DRAW_BACKGROUND;
        scrim->width = ui_px(0.0f);
        scrim->height = ui_px(0.0f);
        card->flags |= UI_DISABLED;
        card->flags &= ~(u32)(UI_DRAW_BACKGROUND | UI_SHADOW);
        card->width = ui_px(0.0f);
        card->height = ui_px(0.0f);
        return 0;
    }

    ui_end(app); /* hdr */

    char sep_k[64];
    uiw_subkey(sep_k, sizeof(sep_k), base, "__sep");
    ui_separator_h(app, sep_k);

    char body_k[64];
    uiw_subkey(body_k, sizeof(body_k), base, "__body");
    UIWidget *body = ui_column(app, body_k);
    body->width = ui_fill();
    body->height = ui_fill();
    body->padding = 12.0f;
    body->gap = 8.0f;
    ui_begin(app, body);

    g_modal_stack[g_modal_depth].open_flag = open_flag;
    g_modal_stack[g_modal_depth].scrim = scrim;
    g_modal_stack[g_modal_depth].card = card;
    g_modal_depth++;
    return 1;
}

void ui_modal_end(App *app) {
    if (!app || g_modal_depth <= 0) return;
    g_modal_depth--;
    UIModalFrame mf = g_modal_stack[g_modal_depth];
    ui_end(app); /* body */
    ui_end(app); /* card */
    ui_end(app); /* scrim */
    if (mf.open_flag && *mf.open_flag && key_went_down(&app->input, KEY_ESCAPE)) {
        uiw_clear_key_down(app, KEY_ESCAPE);
        *mf.open_flag = 0;
        if (mf.scrim) {
            mf.scrim->flags |= UI_DISABLED;
            mf.scrim->flags &= ~(u32)UI_DRAW_BACKGROUND;
            mf.scrim->width = ui_px(0.0f);
            mf.scrim->height = ui_px(0.0f);
        }
        if (mf.card) {
            mf.card->flags |= UI_DISABLED;
            mf.card->flags &= ~(u32)(UI_DRAW_BACKGROUND | UI_SHADOW);
            mf.card->width = ui_px(0.0f);
            mf.card->height = ui_px(0.0f);
        }
    }
}

/* --- Toast / Status Bar --- */

static void uiw_toast_accent_draw(App *app, DrawRect bounds, void *data) {
    const DrawColor *col = (const DrawColor *)data;
    if (!col || bounds.w <= 0 || bounds.h <= 0) return;
    app_rect(app, (f32)bounds.x, (f32)bounds.y, 3.0f, (f32)bounds.h, *col);
}

UIWidget *ui_toast_bar(App *app, const char *key, const char *message, UIRole tone,
                       const char *action_label,
                       b32 *out_action_clicked, b32 *out_dismissed) {
    if (out_action_clicked) *out_action_clicked = 0;
    if (out_dismissed) *out_dismissed = 0;
    if (!app) return NULL;

    const UITheme *th = ui_theme();
    const char *base = (key && key[0]) ? key : "toast";

    DrawColor bg = th->chrome_bg;
    DrawColor border = th->border;
    DrawColor accent = th->border_hot;
    UIRole btn_role = UI_ROLE_SECONDARY;

    if (tone == UI_ROLE_DANGER) {
        bg = th->danger_bg;
        border = th->danger_border;
        accent = th->err;
        btn_role = UI_ROLE_DANGER;
    } else if (tone == UI_ROLE_PRIMARY) {
        bg = th->accent_subtle;
        border = th->focus_border;
        accent = th->accent_fill;
        btn_role = UI_ROLE_PRIMARY;
    }

    UIWidget *bar = ui_row(app, base);
    if (!bar) return NULL;
    bar->width = ui_fill();
    bar->height = ui_px(32.0f);
    bar->pad_x = 10.0f;
    bar->pad_y = 3.0f;
    bar->gap = 8.0f;
    bar->radius = 4.0f;
    bar->flags |= UI_DRAW_BACKGROUND;
    bar->background = bg;
    bar->border = border;
    ui_custom_draw(app, bar, uiw_toast_accent_draw, &accent, sizeof(accent));

    ui_begin(app, bar);

    char msg_k[64];
    uiw_subkey(msg_k, sizeof(msg_k), base, "__msg");
    UIWidget *lbl = ui_label(app, msg_k, "%s", message ? message : "");
    lbl->width = ui_fill();
    lbl->height = ui_fill();
    lbl->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
    lbl->color = (tone == UI_ROLE_DANGER) ? th->text_on_accent : th->text;

    if (action_label && action_label[0]) {
        char act_k[64];
        uiw_subkey(act_k, sizeof(act_k), base, "__act");
        UIWidget *act = ui_button(app, act_k, "%s", action_label);
        ui_apply_role(act, btn_role);
        act->height = ui_px(24.0f);
        act->pad_x = 10.0f;
        act->pad_y = 2.0f;
        if (out_action_clicked && ui_clicked(app, act)) {
            *out_action_clicked = 1;
        }
    }

    if (out_dismissed) {
        char dis_k[64];
        uiw_subkey(dis_k, sizeof(dis_k), base, "__dis");
        UIWidget *dis = ui_icon_button(app, dis_k, UI_ICON_CLOSE, UI_ROLE_QUIET, "Dismiss");
        if (dis) {
            dis->width = ui_px(22.0f);
            dis->height = ui_px(22.0f);
            if (tone == UI_ROLE_DANGER) {
                dis->color = th->text_on_accent;
                dis->color_hot = th->text_on_accent;
            }
            if (ui_clicked(app, dis)) {
                *out_dismissed = 1;
            }
        }
    }

    ui_end(app);
    return bar;
}

/* --- Horizontal Scrubber / Range Bar --- */

typedef struct {
    const App *app;
    u64 key_hash;
    f32 frac;
    f32 track_h;
    f32 mark_start;
    f32 mark_end;
    b32 show_marks;
    b32 interactive;
    b32 hovered;
    b32 dragging;
    f32 hover_frac;
    DrawColor track_color;
    DrawColor fill_color;
    DrawColor head_color;
    DrawColor mark_color;
} UIScrubberDraw;

static void uiw_scrubber_draw(App *app, DrawRect bounds, void *data) {
    const UIScrubberDraw *sd = (const UIScrubberDraw *)data;
    if (!sd || bounds.w <= 0 || bounds.h <= 0) return;

    uiw_scrubber_store_bounds(sd->app, sd->key_hash, bounds);

    const UITheme *th = ui_theme();
    DrawColor track_col = (sd->track_color.a > 0) ? sd->track_color : th->sunken_bg;
    DrawColor fill_col  = (sd->fill_color.a  > 0) ? sd->fill_color  : th->accent_fill;
    DrawColor head_col  = (sd->head_color.a  > 0) ? sd->head_color  : th->text;
    DrawColor mark_col  = (sd->mark_color.a  > 0) ? sd->mark_color  : th->accent_subtle;

    f32 th_px = (sd->track_h > 0.0f) ? sd->track_h : 4.0f;
    if (sd->interactive && (sd->hovered || sd->dragging)) {
        th_px += 2.0f;
    }
    th_px = Min(th_px, (f32)bounds.h);

    f32 tx = (f32)bounds.x;
    f32 tw = (f32)bounds.w;
    f32 ty = (f32)bounds.y + ((f32)bounds.h - th_px) * 0.5f;
    f32 rad = th_px * 0.5f;

    AppRect *trk = app_rect(app, tx, ty, tw, th_px, track_col);
    if (trk) {
        trk->radii[0] = rad;
        trk->radii[1] = rad;
        trk->radii[2] = rad;
        trk->radii[3] = rad;
    }

    if (sd->show_marks) {
        f32 m0 = Clamp(0.0f, Min(sd->mark_start, sd->mark_end), 1.0f);
        f32 m1 = Clamp(0.0f, Max(sd->mark_start, sd->mark_end), 1.0f);
        f32 mx0 = tx + tw * m0;
        f32 mw = tw * (m1 - m0);
        if (mw > 0.5f) {
            app_rect(app, mx0, ty, mw, th_px, mark_col);
        }
        f32 mh = Min((f32)bounds.h, th_px + 6.0f);
        f32 my = (f32)bounds.y + ((f32)bounds.h - mh) * 0.5f;
        app_rect(app, Clamp(tx, mx0, tx + tw - 1.0f), my, 1.0f, mh, th->focus_border);
        app_rect(app, Clamp(tx, tx + tw * m1 - 1.0f, tx + tw - 1.0f), my, 1.0f, mh, th->focus_border);
    }

    f32 f = Clamp(0.0f, sd->frac, 1.0f);
    f32 fw = tw * f;
    if (fw > 0.5f) {
        AppRect *fill = app_rect(app, tx, ty, fw, th_px, fill_col);
        if (fill) {
            fill->radii[0] = rad;
            fill->radii[1] = rad;
            fill->radii[2] = rad;
            fill->radii[3] = rad;
        }
    }

    if (sd->interactive && sd->hovered && !sd->dragging) {
        f32 hx = Clamp(tx, tx + tw * Clamp(0.0f, sd->hover_frac, 1.0f), tx + tw - 1.0f);
        DrawColor ghost = draw_color(head_col.r, head_col.g, head_col.b, 96);
        app_rect(app, hx, (f32)bounds.y + 1.0f, 1.0f, Max(1.0f, (f32)bounds.h - 2.0f), ghost);
    }

    f32 head_w = (sd->interactive && (sd->hovered || sd->dragging)) ? 3.0f : 2.0f;
    f32 head_h = Min((f32)bounds.h, th_px + 8.0f);
    f32 head_x = Clamp(tx, tx + fw - head_w * 0.5f, tx + tw - head_w);
    f32 head_y = (f32)bounds.y + ((f32)bounds.h - head_h) * 0.5f;
    app_rect(app, head_x, head_y, head_w, head_h, head_col);
}

UIScrubberResult ui_scrubber(App *app, const char *key, f32 *frac,
                             b32 interactive, const UIScrubberOpts *opts) {
    UIScrubberResult res;
    MemoryZero(&res, sizeof(res));
    if (!app || !frac) return res;

    *frac = Clamp(0.0f, *frac, 1.0f);
    const char *k = (key && key[0]) ? key : "scrubber";
    u64 kh = uiw_hash_key(k);

    f32 height_px = (opts && opts->height_px > 0.0f) ? opts->height_px : 18.0f;
    f32 track_h   = (opts && opts->track_h_px > 0.0f) ? opts->track_h_px : 4.0f;
    f32 wheel_step = (opts && opts->wheel_step > 0.0f) ? opts->wheel_step : 0.05f;

    u32 flags = interactive ? UI_INTERACTIVE : 0;
    UIWidget *w = ui_box(app, k, flags);
    if (!w) return res;
    w->width = ui_fill();
    w->height = ui_px(height_px);
    w->padding = 0.0f;
    w->gap = 0.0f;
    if (opts && opts->tooltip && opts->tooltip[0]) {
        ui_tooltip(app, w, "%s", opts->tooltip);
    }

    res.bounds = uiw_scrubber_lookup_bounds(app, kh);
    if (interactive) {
        UISignal sig = ui_signal(app, w);
        res.hovered = sig.hovered;
        res.dragging = sig.held;

        if (res.bounds.w > 0) {
            f32 hf = (app->input.mouse_x - (f32)res.bounds.x) / (f32)res.bounds.w;
            res.hover_frac = Clamp(0.0f, hf, 1.0f);
        }

        if (sig.pressed && res.bounds.w > 0) {
            undo_push(app, frac, sizeof(*frac));
            if (*frac != res.hover_frac) {
                *frac = res.hover_frac;
                res.changed = 1;
            }
            res.dragging = 1;
        } else if (sig.held && res.bounds.w > 0) {
            if (*frac != res.hover_frac) {
                *frac = res.hover_frac;
                res.changed = 1;
            }
        } else if (mouse_button_went_up(&app->input, MOUSE_BUTTON_LEFT)) {
            undo_commit(app);
        }

        if (sig.hovered && app->input.wheel_y != 0.0f) {
            f32 next = Clamp(0.0f, *frac + app->input.wheel_y * wheel_step, 1.0f);
            app->input.wheel_y = 0.0f;
            if (next != *frac) {
                undo_push(app, frac, sizeof(*frac));
                *frac = next;
                undo_commit(app);
                res.changed = 1;
            }
        }

        if (res.dragging) {
            ui_set_cursor(app, UI_CURSOR_GRABBING);
        } else if (res.hovered) {
            ui_set_cursor(app, UI_CURSOR_GRAB);
        }
    }

    UIScrubberDraw sd;
    MemoryZero(&sd, sizeof(sd));
    sd.app = app;
    sd.key_hash = kh;
    sd.frac = *frac;
    sd.track_h = track_h;
    sd.interactive = interactive;
    sd.hovered = res.hovered;
    sd.dragging = res.dragging;
    sd.hover_frac = res.hover_frac;
    if (opts) {
        sd.mark_start = opts->mark_start;
        sd.mark_end = opts->mark_end;
        sd.show_marks = opts->show_marks;
        sd.track_color = opts->track_color;
        sd.fill_color = opts->fill_color;
        sd.head_color = opts->head_color;
        sd.mark_color = opts->mark_color;
    }
    ui_custom_draw(app, w, uiw_scrubber_draw, &sd, sizeof(sd));
    return res;
}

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
        uiw_rect_contains(list_rect, app->input.mouse_x, app->input.mouse_y)) {
        f32 lines = get_scroll_lines(&app->input, Max(1, res.vis_rows));
        st->target_px = Clamp(0.0f, st->target_px - app->input.wheel_y * lines * (f32)rh, max_px);
        app->input.wheel_y = 0.0f;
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

/* --- Fuzzy Command Palette --- */

typedef struct {
    const App *app;
    u64        key_hash;
    i32        scroll_top;
    b32        dragging_sb;
    f32        drag_grab_y;
    DrawRect   sb_bounds;
    b32        has_sb_bounds;
} UIPaletteState;

#define UIW_PALETTE_STATE_CAP 8
static UIPaletteState g_palette_states[UIW_PALETTE_STATE_CAP];
static i32 g_palette_state_next = 0;

static UIPaletteState *uiw_palette_state_get(const App *app, const char *base) {
    u64 kh = uiw_hash_key(base);
    for (i32 i = 0; i < UIW_PALETTE_STATE_CAP; ++i) {
        if (g_palette_states[i].app == app && g_palette_states[i].key_hash == kh) {
            return &g_palette_states[i];
        }
    }
    i32 slot = g_palette_state_next % UIW_PALETTE_STATE_CAP;
    g_palette_state_next++;
    MemoryZero(&g_palette_states[slot], sizeof(g_palette_states[slot]));
    g_palette_states[slot].app = app;
    g_palette_states[slot].key_hash = kh;
    return &g_palette_states[slot];
}

typedef struct {
    UIPaletteState *ps;
    f32             thumb_frac;
    f32             scroll_frac;
    b32             hot;
    b32             dragging;
} UIPaletteSbDraw;

static void uiw_draw_palette_scrollbar(App *app, DrawRect bounds, void *raw) {
    const UIPaletteSbDraw *d = (const UIPaletteSbDraw *)raw;
    if (!d || bounds.w <= 0 || bounds.h <= 0) return;
    if (d->ps) {
        d->ps->sb_bounds = bounds;
        d->ps->has_sb_bounds = 1;
    }
    const UITheme *th = ui_theme();
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, th->sunken_bg);
    f32 th_px = Max(22.0f, (f32)bounds.h * Clamp(0.05f, d->thumb_frac, 1.0f));
    if (th_px > (f32)bounds.h) th_px = (f32)bounds.h;
    f32 travel = Max(0.0f, (f32)bounds.h - th_px);
    f32 ty = (f32)bounds.y + travel * Clamp(0.0f, d->scroll_frac, 1.0f);
    DrawColor col = d->dragging ? th->focus_border : (d->hot ? th->text_muted : th->border);
    app_rect(app, (f32)bounds.x + 1.0f, ty + 1.0f, Max(2.0f, (f32)bounds.w - 2.0f), Max(6.0f, th_px - 2.0f), col);
}

static i32 uiw_palette_fuzzy_score(const char *query, i32 qlen, const char *text, i32 tlen) {
    if (!query || qlen <= 0) return 0;
    if (!text || tlen <= 0) return -1;
    i32 direct = fastc_fuzzy_score(query, qlen, text, tlen);
    if (direct >= 0) return direct + 40;
    /* Multi-word out-of-order fallback (e.g. "crop clear" matches "Clear Song Crop"). */
    b32 has_space = 0;
    for (i32 i = 0; i < qlen; ++i) {
        if (query[i] == ' ') {
            has_space = 1;
            break;
        }
    }
    if (!has_space) return -1;
    i32 sum = 0;
    i32 words = 0;
    i32 p = 0;
    while (p < qlen && words < 8) {
        while (p < qlen && query[p] == ' ') p++;
        if (p >= qlen) break;
        i32 ws = p;
        while (p < qlen && query[p] != ' ') p++;
        i32 wl = p - ws;
        i32 s = fastc_fuzzy_score(query + ws, wl, text, tlen);
        if (s < 0) return -1;
        sum += s;
        words++;
    }
    return words > 0 ? (sum / words) : -1;
}

i32 ui_command_palette(App *app, const char *key, b32 *open_flag,
                       char *query_buf, i32 query_cap, i32 *selected_idx,
                       const UICommandItem *items, i32 item_count) {
    if (!app || !open_flag || !*open_flag || !query_buf || query_cap <= 0) {
        return -1;
    }

    const char *base = (key && key[0]) ? key : "cmd_palette";
    UIPaletteState *ps = uiw_palette_state_get(app, base);
    const f32 pal_w = 560.0f;
    const f32 pal_max_h = 412.0f;
    if (!ui_modal_begin(app, base, pal_w, pal_max_h, "Command Palette", open_flag)) {
        ps->dragging_sb = 0;
        ps->scroll_top = 0;
        return -1;
    }

    const UITheme *th = ui_theme();
    i32 triggered_id = -1;
    b32 did_trigger = 0;

    char qrow_k[64];
    uiw_subkey(qrow_k, sizeof(qrow_k), base, "__qrow");
    UIWidget *qrow = ui_row(app, qrow_k);
    qrow->width = ui_fill();
    qrow->gap = 8.0f;
    ui_begin(app, qrow);

    char tb_k[64];
    uiw_subkey(tb_k, sizeof(tb_k), base, "__q");
    UIWidget *tb = ui_textbox(app, tb_k, query_buf, query_cap);
    f32 pal_fpx = (tb->font_px > 0.0f) ? tb->font_px : (app->text.size > 0.0f ? app->text.size : 14.0f);
    i32 row_h = Max(28, (i32)(pal_fpx * 1.45f) + 8);
    i32 tb_h  = Max(30, row_h + 2);
    qrow->height = ui_px((f32)tb_h);
    tb->width = ui_fill();
    tb->height = ui_px((f32)tb_h);
    tb->flags |= UI_MONO;
    tb->background = th->sunken_bg;
    tb->border = th->border;
    tb->color = th->text;
    tb->radius = 4.0f;

    /* Filter after ui_textbox so text typed on the same frame as Enter takes effect immediately. */
    i32 qlen = (i32)cstr_len(query_buf);
    i32 order[FASTC_PALETTE_MAX_ITEMS];
    i32 scores[FASTC_PALETTE_MAX_ITEMS];
    i32 match_count = 0;

    if (items && item_count > 0) {
        for (i32 i = 0; i < item_count; i++) {
            const char *lbl = items[i].label ? items[i].label : "";
            const char *cat = items[i].category ? items[i].category : "";
            i32 score = 0;
            if (qlen == 0) {
                if (match_count >= FASTC_PALETTE_MAX_ITEMS) break;
                order[match_count] = i;
                scores[match_count] = 0;
                match_count++;
                continue;
            }
            i32 llen = (i32)cstr_len(lbl);
            i32 ls = uiw_palette_fuzzy_score(query_buf, qlen, lbl, llen);
            i32 cs = -1;
            if (cat[0]) {
                cs = uiw_palette_fuzzy_score(query_buf, qlen, cat, (i32)cstr_len(cat));
            }
            if (ls < 0 && cs < 0) continue;
            score = (ls >= 0) ? ls : (cs / 2);
            if (ls >= 0 && cs >= 0) score += 20;

            /* Iterative insertion sort descending by score, bounded at 128 items. */
            if (match_count < FASTC_PALETTE_MAX_ITEMS) {
                i32 pos = match_count++;
                while (pos > 0 && scores[pos - 1] < score) {
                    scores[pos] = scores[pos - 1];
                    order[pos] = order[pos - 1];
                    pos--;
                }
                scores[pos] = score;
                order[pos] = i;
            } else if (score > scores[FASTC_PALETTE_MAX_ITEMS - 1]) {
                i32 pos = FASTC_PALETTE_MAX_ITEMS - 1;
                while (pos > 0 && scores[pos - 1] < score) {
                    scores[pos] = scores[pos - 1];
                    order[pos] = order[pos - 1];
                    pos--;
                }
                scores[pos] = score;
                order[pos] = i;
            }
        }
    }

    char cnt_k[64];
    uiw_subkey(cnt_k, sizeof(cnt_k), base, "__cnt");
    UIWidget *cnt_lbl = (qlen > 0)
        ? ui_label(app, cnt_k, "%d / %d", match_count, item_count)
        : ui_label(app, cnt_k, "%d", item_count);
    cnt_lbl->width = ui_text_size();
    cnt_lbl->height = ui_px((f32)tb_h);
    cnt_lbl->pad_x = 4.0f;
    cnt_lbl->font_px = 12.0f;
    cnt_lbl->flags |= UI_MONO;
    cnt_lbl->color = th->text_dim;

    ui_end(app); /* qrow */

    if (!ui_has_text_focus(app)) {
        ui_focus(app, tb);
    }

    UISignal tb_sig = ui_signal(app, tb);
    if (tb_sig.changed) {
        if (selected_idx) *selected_idx = 0;
        ps->scroll_top = 0;
    }

    /* Compute exact visible row count from actual modal height so bottom rows never clip. */
    i32 sh = Max(0, app->input.screen_h);
    f32 card_h = Min(pal_max_h, Max(120.0f, (f32)sh - 32.0f));
    if (sh > 0 && card_h > (f32)sh) card_h = (f32)sh;
    /* Chrome: 36 (hdr) + 1 (sep) + 24 (body pad) + tb_h + 8 (gap) + 1 (sep) + 8 (gap) = 78 + tb_h */
    i32 list_avail = Max(row_h, (i32)card_h - (78 + tb_h));
    i32 row_step = row_h + 2;
    i32 max_vis = Clamp(1, (list_avail + 2) / Max(1, row_step), 10);
    i32 max_scroll = Max(0, match_count - max_vis);
    ps->scroll_top = Clamp(0, ps->scroll_top, max_scroll);

    i32 sel = selected_idx ? *selected_idx : 0;
    b32 kb_moved = 0;
    if (match_count <= 0) {
        sel = 0;
        ps->scroll_top = 0;
    } else {
        sel = Clamp(0, sel, match_count - 1);
        if (key_went_down(&app->input, KEY_DOWN) || key_repeat(&app->input, KEY_DOWN)) {
            sel = (sel + 1) % match_count;
            kb_moved = 1;
            uiw_clear_key_down(app, KEY_DOWN);
        } else if (key_went_down(&app->input, KEY_UP) || key_repeat(&app->input, KEY_UP)) {
            sel = (sel + match_count - 1) % match_count;
            kb_moved = 1;
            uiw_clear_key_down(app, KEY_UP);
        } else if (key_went_down(&app->input, KEY_PAGEDOWN) || key_repeat(&app->input, KEY_PAGEDOWN)) {
            sel = Min(match_count - 1, sel + max_vis);
            kb_moved = 1;
            uiw_clear_key_down(app, KEY_PAGEDOWN);
        } else if (key_went_down(&app->input, KEY_PAGEUP) || key_repeat(&app->input, KEY_PAGEUP)) {
            sel = Max(0, sel - max_vis);
            kb_moved = 1;
            uiw_clear_key_down(app, KEY_PAGEUP);
        }
        if (kb_moved) {
            if (sel < ps->scroll_top) ps->scroll_top = sel;
            else if (sel >= ps->scroll_top + max_vis) ps->scroll_top = sel - max_vis + 1;
            ps->scroll_top = Clamp(0, ps->scroll_top, max_scroll);
        }
        if (app->input.wheel_y != 0.0f) {
            f32 lines = get_scroll_lines(&app->input, max_vis);
            f32 raw_d = -app->input.wheel_y * lines;
            i32 delta = (i32)(raw_d >= 0.0f ? (raw_d + 0.5f) : (raw_d - 0.5f));
            if (delta == 0) delta = (app->input.wheel_y < 0.0f) ? 1 : -1;
            ps->scroll_top = Clamp(0, ps->scroll_top + delta, max_scroll);
            app->input.wheel_y = 0.0f;
        }
    }
    if (selected_idx) *selected_idx = sel;

    if (match_count > 0 && key_went_down(&app->input, KEY_ENTER)) {
        triggered_id = items[order[sel]].id;
        did_trigger = 1;
        *open_flag = 0;
        ps->dragging_sb = 0;
        ps->scroll_top = 0;
        uiw_clear_key_down(app, KEY_ENTER);
    }

    char sep_k[64];
    uiw_subkey(sep_k, sizeof(sep_k), base, "__sep");
    ui_separator_h(app, sep_k);

    /* Scrollbar interaction (computed before row rendering so scroll_top is immediate with 0-frame lag). */
    b32 show_sb = (match_count > max_vis) ? 1 : 0;
    if (!show_sb || !mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT)) {
        ps->dragging_sb = 0;
    }
    if (show_sb && ps->has_sb_bounds && ps->sb_bounds.h > 0) {
        DrawRect sb = ps->sb_bounds;
        f32 track_y = (f32)sb.y;
        f32 track_h = (f32)sb.h;
        f32 thumb_h = Max(22.0f, track_h * ((f32)max_vis / (f32)match_count));
        if (thumb_h > track_h) thumb_h = track_h;
        f32 travel = Max(1.0f, track_h - thumb_h);
        f32 thumb_y = track_y + travel * ((f32)ps->scroll_top / (f32)Max(1, max_scroll));
        f32 mx = app->input.mouse_x;
        f32 my = app->input.mouse_y;
        b32 in_sb = (mx >= (f32)sb.x - 2.0f && mx <= (f32)(sb.x + sb.w) + 2.0f &&
                     my >= track_y && my <= track_y + track_h) ? 1 : 0;
        if (in_sb && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
            ps->dragging_sb = 1;
            if (my >= thumb_y && my <= thumb_y + thumb_h) {
                ps->drag_grab_y = my - thumb_y;
            } else {
                ps->drag_grab_y = thumb_h * 0.5f;
                f32 t = Clamp(0.0f, (my - track_y - ps->drag_grab_y) / travel, 1.0f);
                ps->scroll_top = Clamp(0, (i32)(t * (f32)max_scroll + 0.5f), max_scroll);
            }
        }
        if (ps->dragging_sb && mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT)) {
            f32 t = Clamp(0.0f, (my - track_y - ps->drag_grab_y) / travel, 1.0f);
            ps->scroll_top = Clamp(0, (i32)(t * (f32)max_scroll + 0.5f), max_scroll);
            ui_set_cursor(app, UI_CURSOR_HAND);
        } else if (in_sb) {
            ui_set_cursor(app, UI_CURSOR_HAND);
        }
    }

    char brow_k[64];
    uiw_subkey(brow_k, sizeof(brow_k), base, "__brow");
    UIWidget *brow = ui_row(app, brow_k);
    brow->width = ui_fill();
    brow->height = ui_fill();
    brow->gap = show_sb ? 6.0f : 0.0f;
    ui_begin(app, brow);

    char list_k[64];
    uiw_subkey(list_k, sizeof(list_k), base, "__list");
    UIWidget *list = ui_column(app, list_k);
    list->width = ui_fill();
    list->height = ui_fill();
    list->padding = 0.0f;
    list->gap = 2.0f;
    ui_begin(app, list);

    b32 mouse_moved = (app->input.mouse_dx != 0.0f || app->input.mouse_dy != 0.0f) ? 1 : 0;

    if (match_count == 0) {
        char empty_k[64];
        uiw_subkey(empty_k, sizeof(empty_k), base, "__empty");
        UIWidget *empty = ui_label(app, empty_k, "%s",
                                   (item_count <= 0) ? "No commands" : "No matching commands");
        empty->width = ui_fill();
        empty->height = ui_px((f32)row_h);
        empty->flags |= UI_ALIGN_CENTER;
        empty->color = th->text_muted;
    } else {
        i32 start = Clamp(0, ps->scroll_top, max_scroll);
        i32 end = Min(match_count, start + max_vis);
        for (i32 r = start; r < end; r++) {
            const UICommandItem *it = &items[order[r]];
            b32 is_sel = (r == sel);

            char row_k[64];
            uiw_subkey_idx(row_k, sizeof(row_k), base, "__r", r);
            UIWidget *row = ui_box(app, row_k,
                                   UI_LAYOUT_ROW | UI_INTERACTIVE | UI_DRAW_BACKGROUND);
            row->width = ui_fill();
            row->height = ui_px((f32)row_h);
            row->pad_x = 8.0f;
            row->pad_y = 2.0f;
            row->gap = 8.0f;
            row->radius = 3.0f;
            row->background = is_sel ? th->row_selected : th->popup_bg;
            row->bg_hot = th->row_hover;
            row->bg_active = th->chrome_active_bg;
            row->border = is_sel ? th->focus_border : draw_color(0, 0, 0, 0);

            UISignal rsig = ui_signal(app, row);
            if (rsig.hovered && !ps->dragging_sb) {
                ui_set_cursor(app, UI_CURSOR_HAND);
                if (mouse_moved && selected_idx) {
                    *selected_idx = r;
                    sel = r;
                }
            }
            if (rsig.clicked && !ps->dragging_sb && !did_trigger) {
                triggered_id = it->id;
                did_trigger = 1;
                *open_flag = 0;
                ps->dragging_sb = 0;
                ps->scroll_top = 0;
            }

            ui_begin(app, row);

            if (it->category && it->category[0]) {
                char cat_k[64];
                uiw_subkey_idx(cat_k, sizeof(cat_k), base, "__c", r);
                UIWidget *cat = ui_label(app, cat_k, "%s", it->category);
                cat->width = ui_text_size();
                cat->height = ui_fill();
                cat->color = th->text_dim;
            }

            char lbl_k[64];
            uiw_subkey_idx(lbl_k, sizeof(lbl_k), base, "__l", r);
            UIWidget *lbl = ui_label(app, lbl_k, "%s", it->label ? it->label : "");
            lbl->width = ui_fill();
            lbl->height = ui_fill();
            lbl->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
            if (is_sel) lbl->flags |= UI_BOLD;
            lbl->color = is_sel ? th->text : th->text_muted;

            if (it->hint && it->hint[0]) {
                char hnt_k[64];
                uiw_subkey_idx(hnt_k, sizeof(hnt_k), base, "__h", r);
                UIWidget *hnt = ui_label(app, hnt_k, "%s", it->hint);
                hnt->width = ui_text_size();
                hnt->height = ui_fill();
                hnt->pad_x = 2.0f;
                hnt->flags |= UI_MONO;
                hnt->color = th->text_muted;
            }

            ui_end(app);
        }
    }

    ui_end(app); /* list */

    if (show_sb) {
        char sb_k[64];
        uiw_subkey(sb_k, sizeof(sb_k), base, "__sb");
        UIWidget *sb_w = ui_box(app, sb_k, UI_INTERACTIVE);
        sb_w->width = ui_px(10.0f);
        sb_w->height = ui_fill();
        UISignal sb_sig = ui_signal(app, sb_w);
        UIPaletteSbDraw sbd;
        MemoryZero(&sbd, sizeof(sbd));
        sbd.ps = ps;
        sbd.thumb_frac = (f32)max_vis / (f32)Max(1, match_count);
        sbd.scroll_frac = (f32)ps->scroll_top / (f32)Max(1, max_scroll);
        sbd.hot = sb_sig.hovered;
        sbd.dragging = ps->dragging_sb;
        ui_custom_draw(app, sb_w, uiw_draw_palette_scrollbar, &sbd, sizeof(sbd));
    }

    ui_end(app); /* brow */
    ui_modal_end(app);
    if (!*open_flag) {
        ps->dragging_sb = 0;
        ps->scroll_top = 0;
    }
    return did_trigger ? triggered_id : -1;
}

/* --- Live-Preview Theme Dropdown --- */

b32 ui_theme_dropdown(App *app, const char *key, i32 *committed_id, i32 *preview_id) {
    if (!app || !committed_id) return 0;

    static const char *const k_theme_names[UI_THEME_COUNT] = {
        "Slate Dark",
        "Paper Light",
        "Midnight",
        "High Contrast",
    };

    *committed_id = Clamp(0, *committed_id, UI_THEME_COUNT - 1);
    i32 local_preview = preview_id ? Clamp(0, *preview_id, UI_THEME_COUNT - 1) : *committed_id;

    UIWidget *dd = ui_dropdown(app, key ? key : "theme_dd",
                               committed_id, &local_preview,
                               k_theme_names, UI_THEME_COUNT);
    b32 changed = dd ? ui_signal(app, dd).changed : 0;

    local_preview = Clamp(0, local_preview, UI_THEME_COUNT - 1);
    if (preview_id) *preview_id = local_preview;
    ui_set_theme_preset((UIThemeId)local_preview);
    return changed;
}

/* --- Keyboard Shortcut Cheatsheet Modal --- */

static void uiw_keybind_col(App *app, const char *base, const char *col_tag,
                            const UIKeybindEntry *entries, i32 start, i32 end) {
    const UITheme *th = ui_theme();
    char col_k[64];
    uiw_subkey(col_k, sizeof(col_k), base, col_tag);
    UIWidget *col = ui_column(app, col_k);
    col->width = ui_fill();
    col->height = ui_fill();
    col->padding = 0.0f;
    col->gap = 6.0f;
    ui_begin(app, col);

    for (i32 i = start; i < end; i++) {
        char row_k[64];
        uiw_subkey_idx(row_k, sizeof(row_k), base, "__kb", i);
        UIWidget *row = ui_row(app, row_k);
        row->width = ui_fill();
        row->height = ui_px(24.0f);
        row->padding = 0.0f;
        row->gap = 8.0f;
        ui_begin(app, row);

        char chip_k[64];
        uiw_subkey_idx(chip_k, sizeof(chip_k), base, "__kbc", i);
        UIWidget *chip = ui_label(app, chip_k, "%s",
                                  entries[i].keys ? entries[i].keys : "");
        chip->width = ui_px(96.0f);
        chip->height = ui_fill();
        chip->pad_x = 6.0f;
        chip->pad_y = 2.0f;
        chip->radius = 3.0f;
        chip->flags |= UI_MONO | UI_ALIGN_CENTER | UI_DRAW_BACKGROUND;
        chip->background = th->chrome_bg;
        chip->border = th->border;
        chip->color = th->text;

        char desc_k[64];
        uiw_subkey_idx(desc_k, sizeof(desc_k), base, "__kbd", i);
        UIWidget *desc = ui_label(app, desc_k, "%s",
                                  entries[i].desc ? entries[i].desc : "");
        desc->width = ui_fill();
        desc->height = ui_fill();
        desc->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
        desc->color = th->text_muted;

        ui_end(app);
    }

    ui_end(app);
}

void ui_keybind_sheet(App *app, const char *key, b32 *open_flag,
                      const char *title, const UIKeybindEntry *entries, i32 count) {
    if (!app || !open_flag || !*open_flag) return;
    const char *base = (key && key[0]) ? key : "keybinds";
    const char *hdr = (title && title[0]) ? title : "Keyboard Shortcuts";
    if (!ui_modal_begin(app, base, 560.0f, 400.0f, hdr, open_flag)) {
        return;
    }

    if (!entries || count <= 0) {
        char empty_k[64];
        uiw_subkey(empty_k, sizeof(empty_k), base, "__empty");
        UIWidget *empty = ui_label(app, empty_k, "No shortcuts defined");
        empty->width = ui_fill();
        empty->height = ui_px(28.0f);
        empty->flags |= UI_ALIGN_CENTER;
        empty->color = ui_theme()->text_muted;
    } else if (count <= 4) {
        uiw_keybind_col(app, base, "__col0", entries, 0, count);
    } else {
        char grid_k[64];
        uiw_subkey(grid_k, sizeof(grid_k), base, "__grid");
        UIWidget *grid = ui_row(app, grid_k);
        grid->width = ui_fill();
        grid->height = ui_fill();
        grid->padding = 0.0f;
        grid->gap = 12.0f;
        ui_begin(app, grid);

        i32 half = (count + 1) / 2;
        uiw_keybind_col(app, base, "__col0", entries, 0, half);

        char sep_k[64];
        uiw_subkey(sep_k, sizeof(sep_k), base, "__vsep");
        ui_separator_v(app, sep_k, 0.0f);

        uiw_keybind_col(app, base, "__col1", entries, half, count);
        ui_end(app);
    }

    ui_modal_end(app);
}
