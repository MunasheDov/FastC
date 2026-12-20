#include "widget_helpers.h"

typedef struct {
    const App *app;
    u64 key_hash;
    DrawRect bounds;
} UIScrubberBoundsSlot;

#define UIW_SCRUBBER_CACHE_CAP 16
static UIScrubberBoundsSlot g_scrubber_cache[UIW_SCRUBBER_CACHE_CAP];
static i32 g_scrubber_cache_next = 0;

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
