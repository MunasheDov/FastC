/* Highlight stripe drawn on the left edge of the actively playing row in its source lister. */
internal void mp_draw_playing_accent(App *app, DrawRect bounds, void *raw) {
    (void)raw;
    app_rect(app, (f32)bounds.x, (f32)bounds.y + 2.0f, 3.0f, Max(4.0f, (f32)bounds.h - 4.0f),
             ui_theme()->ok);
}


typedef struct {
    f32 thumb_frac;
    f32 scroll_frac;
    b32 hot;
    b32 dragging;
    DrawRect *out_bounds;
    b32 *out_has_bounds;
} MpModalSbDraw;

internal void mp_draw_modal_sb(App *app, DrawRect bounds, void *raw) {
    const MpModalSbDraw *d = (const MpModalSbDraw *)raw;
    if (!d || bounds.w <= 0 || bounds.h <= 0) return;
    if (d->out_bounds) *d->out_bounds = bounds;
    if (d->out_has_bounds) *d->out_has_bounds = 1;
    const UITheme *th = ui_theme();
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, th->sunken_bg);
    f32 th_px = Max(20.0f, (f32)bounds.h * Clamp(0.05f, d->thumb_frac, 1.0f));
    if (th_px > (f32)bounds.h) th_px = (f32)bounds.h;
    f32 travel = Max(0.0f, (f32)bounds.h - th_px);
    f32 ty = (f32)bounds.y + travel * Clamp(0.0f, d->scroll_frac, 1.0f);
    DrawColor col = d->dragging ? th->focus_border : (d->hot ? th->text_muted : th->border);
    app_rect(app, (f32)bounds.x + 1.0f, ty + 1.0f, Max(2.0f, (f32)bounds.w - 2.0f), Max(6.0f, th_px - 2.0f), col);
}

static UIVListState g_sfm_vlist;
static i32          g_sfm_drag_mode = 0;
static DrawRect     g_sfm_sb_bounds = { 0, 0, 0, 0 };
static b32          g_sfm_has_sb_bounds = 0;

typedef struct {
    u32  kind;
    f32  alpha;
    char text[160];
} MpToastDrawData;

internal void mp_draw_toast_overlay(App *app, DrawRect bounds, void *raw) {
    const MpToastDrawData *d = (const MpToastDrawData *)raw;
    if (!d || !d->text[0] || d->alpha <= 0.01f) return;
    const UITheme *th = ui_theme();
    f32 a = Clamp(0.0f, d->alpha, 1.0f);
    u8 bg_a = (u8)Clamp(0, (i32)(250.0f * a + 0.5f), 255);
    u8 fg_a = (u8)Clamp(0, (i32)(255.0f * a + 0.5f), 255);
    DrawColor bg = draw_color(th->chrome_bg.r, th->chrome_bg.g, th->chrome_bg.b, bg_a);
    DrawColor brd = th->border;
    DrawColor stripe = th->ok;
    if (d->kind == MEDIA_TOAST_ERR) {
        brd = th->err;
        stripe = th->err;
    } else if (d->kind == MEDIA_TOAST_WARN) {
        brd = th->warn;
        stripe = th->warn;
    } else if (d->kind == MEDIA_TOAST_INFO) {
        stripe = th->text_muted;
    } else {
        brd = th->focus_border;
        stripe = th->ok;
    }
    brd.a = bg_a;
    stripe.a = fg_a;
    DrawColor fg = draw_color(th->text.r, th->text.g, th->text.b, fg_a);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, bg);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, 1.0f, brd);
    app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, brd);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, 1.0f, (f32)bounds.h, brd);
    app_rect(app, (f32)(bounds.x + bounds.w - 1), (f32)bounds.y, 1.0f, (f32)bounds.h, brd);
    app_rect(app, (f32)bounds.x + 1.0f, (f32)bounds.y + 3.0f, 3.0f, Max(4.0f, (f32)bounds.h - 6.0f), stripe);
    DrawRect tclip = draw_rect(bounds.x + 8, bounds.y + 2, Max(8, bounds.w - 14), Max(8, bounds.h - 4));
    f32 fpx = (app && app->text.size > 0.0f) ? app->text.size : 14.0f;
    char fit[160];
    ui_fit_ellipsis_px(app, FONT_REGULAR, fpx, d->text, (f32)(tclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
    app_text(app, (f32)(bounds.x + 12), (f32)(bounds.y + (bounds.h - (i32)(fpx * 1.15f)) / 2), tclip, fg, 0, "%s", fit);
}

typedef struct {
    f32  alpha;
    char badge[64];
} MpFlyPillData;

internal void mp_draw_sf_fly_pill(App *app, DrawRect bounds, void *raw) {
    const MpFlyPillData *d = (const MpFlyPillData *)raw;
    if (!d || !d->badge[0] || d->alpha <= 0.01f) return;
    const UITheme *th = ui_theme();
    f32 a = Clamp(0.0f, d->alpha, 1.0f);
    u8 bg_a = (u8)Clamp(0, (i32)(245.0f * a + 0.5f), 255);
    u8 fg_a = (u8)Clamp(0, (i32)(255.0f * a + 0.5f), 255);
    DrawColor bg = draw_color(th->accent_subtle.r, th->accent_subtle.g, th->accent_subtle.b, bg_a);
    DrawColor brd = draw_color(th->ok.r, th->ok.g, th->ok.b, fg_a);
    DrawColor fg = draw_color(th->text.r, th->text.g, th->text.b, fg_a);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, bg);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, 1.0f, brd);
    app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, brd);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, 1.0f, (f32)bounds.h, brd);
    app_rect(app, (f32)(bounds.x + bounds.w - 1), (f32)bounds.y, 1.0f, (f32)bounds.h, brd);
    DrawRect tclip = draw_rect(bounds.x + 4, bounds.y + 1, Max(8, bounds.w - 8), Max(8, bounds.h - 2));
    f32 fpx = (app && app->text.size > 0.0f) ? app->text.size : 14.0f;
    char fit[64];
    ui_fit_ellipsis_px(app, FONT_REGULAR, fpx, d->badge, (f32)(tclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
    app_text(app, (f32)(bounds.x + 8), (f32)(bounds.y + (bounds.h - (i32)(fpx * 1.15f)) / 2), tclip, fg, 0, "%s", fit);
}

typedef struct {
    i32  lib_x, lib_y, lib_w, lib_h;
    i32  pl_x, pl_y, pl_w, pl_h;
    b32  full_window;      /* 1 for SoundFont-only or unsupported drop (pane-agnostic) */
    b32  on_playlist;      /* 1 if cursor is over Playlist pane */
    b32  is_warn;          /* 1 if nothing supported in dropped payload */
    b32  is_sf_accent;     /* 1 if SoundFont-only accent */
    char badge[32];        /* e.g. "LIBRARY", "PLAYLIST", "SOUNDFONT", "UNSUPPORTED" */
    char title[128];       /* primary action headline */
    char line1[160];       /* concrete items / counts */
    char line2[160];       /* SoundFont note or behavior / skipped summary */
    char line3[128];       /* optional skipped-files line when line2 holds SoundFont info */
    char other_title[48];  /* inactive pane label */
    char other_hint[96];   /* inactive pane 1-line hint */
} MpDragOverlayData;

internal void mp_draw_box_outline(App *app, f32 x, f32 y, f32 w, f32 h, f32 t, DrawColor col) {
    app_rect(app, x, y, w, t, col);
    app_rect(app, x, y + h - t, w, t, col);
    app_rect(app, x, y, t, h, col);
    app_rect(app, x + w - t, y, t, h, col);
}

internal void mp_draw_drag_hover_overlay(App *app, DrawRect bounds, void *raw) {
    const MpDragOverlayData *d = (const MpDragOverlayData *)raw;
    if (!d) return;
    const UITheme *th = ui_theme();
    f32 base_fpx = (app && app->text.size > 0.0f) ? app->text.size : 14.0f;

    /* Subtle full-area translucent veil so drop targets read cleanly over dense track lists. */
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h,
             draw_color(0, 0, 0, 128));

    DrawColor accent = d->is_warn ? th->warn : (d->is_sf_accent ? th->ok : th->focus_border);
    DrawColor active_tint = draw_color(accent.r, accent.g, accent.b, 26);
    DrawColor active_brd = draw_color(accent.r, accent.g, accent.b, 230);
    DrawColor idle_brd = draw_color(th->border.r, th->border.g, th->border.b, 170);

    i32 act_x = bounds.x + 8;
    i32 act_y = bounds.y + 8;
    i32 act_w = Max(40, bounds.w - 16);
    i32 act_h = Max(40, bounds.h - 16);

    if (d->full_window) {
        app_rect(app, (f32)act_x, (f32)act_y, (f32)act_w, (f32)act_h, active_tint);
        mp_draw_box_outline(app, (f32)act_x, (f32)act_y, (f32)act_w, (f32)act_h, 2.0f, active_brd);
    } else {
        i32 lx = d->lib_x + 6;
        i32 ly = d->lib_y + 6;
        i32 lw = Max(40, d->lib_w - 12);
        i32 lh = Max(40, d->lib_h - 12);
        i32 px = d->pl_x + 6;
        i32 py = d->pl_y + 6;
        i32 pw = Max(40, d->pl_w - 12);
        i32 ph = Max(40, d->pl_h - 12);

        if (d->on_playlist) {
            act_x = px;
            act_y = py;
            act_w = pw;
            act_h = ph;
            mp_draw_box_outline(app, (f32)lx, (f32)ly, (f32)lw, (f32)lh, 1.0f, idle_brd);
            app_rect(app, (f32)px, (f32)py, (f32)pw, (f32)ph, active_tint);
            mp_draw_box_outline(app, (f32)px, (f32)py, (f32)pw, (f32)ph, 2.0f, active_brd);
        } else {
            act_x = lx;
            act_y = ly;
            act_w = lw;
            act_h = lh;
            app_rect(app, (f32)lx, (f32)ly, (f32)lw, (f32)lh, active_tint);
            mp_draw_box_outline(app, (f32)lx, (f32)ly, (f32)lw, (f32)lh, 2.0f, active_brd);
            mp_draw_box_outline(app, (f32)px, (f32)py, (f32)pw, (f32)ph, 1.0f, idle_brd);
        }

        /* Compact inactive-pane hint card so pane-aware dropping is immediately clear. */
        i32 oth_x = d->on_playlist ? lx : px;
        i32 oth_y = d->on_playlist ? ly : py;
        i32 oth_w = d->on_playlist ? lw : pw;
        i32 oth_h = d->on_playlist ? lh : ph;
        if (d->other_title[0] && oth_w >= 170 && oth_h >= 90) {
            i32 hw = Clamp(150, oth_w - 32, 310);
            i32 hh = 56;
            i32 hx = oth_x + (oth_w - hw) / 2;
            i32 hy = oth_y + (oth_h - hh) / 2;
            DrawColor hbg = draw_color(th->panel_bg.r, th->panel_bg.g, th->panel_bg.b, 232);
            app_rect(app, (f32)hx, (f32)hy, (f32)hw, (f32)hh, hbg);
            mp_draw_box_outline(app, (f32)hx, (f32)hy, (f32)hw, (f32)hh, 1.0f, idle_brd);
            DrawRect hclip = draw_rect(hx + 10, hy + 4, Max(20, hw - 20), hh - 8);
            char hfit[96];
            ui_fit_ellipsis_px(app, FONT_BOLD, base_fpx, d->other_title, (f32)(hclip.w - 4), -1.0f, -1.0f, 0, hfit, (i32)sizeof(hfit));
            app_text(app, (f32)(hx + 12), (f32)(hy + 10), hclip, th->text_muted, UI_BOLD, "%s", hfit);
            if (d->other_hint[0]) {
                ui_fit_ellipsis_px(app, FONT_REGULAR, base_fpx, d->other_hint, (f32)(hclip.w - 4), -1.0f, -1.0f, 0, hfit, (i32)sizeof(hfit));
                app_text(app, (f32)(hx + 12), (f32)(hy + 30), hclip, th->text_dim, 0, "%s", hfit);
            }
        }
    }

    /* Primary Adaptive Action Card inside the active drop target. */
    i32 nlines = 2;
    if (d->line1[0]) nlines++;
    if (d->line2[0]) nlines++;
    if (d->line3[0]) nlines++;
    i32 line_step = Max(20, (i32)(base_fpx * 1.55f));
    i32 max_cw = Max(40, act_w - 16);
    i32 cw = Clamp(Min(220, max_cw), act_w - 36, d->full_window ? 520 : 450);
    if (cw > max_cw) cw = max_cw;
    i32 ch = Min(act_h - 20, 26 + nlines * line_step + 12);
    if (ch < 74) ch = Min(act_h - 8, 74);
    i32 cx = act_x + (act_w - cw) / 2;
    i32 cy = act_y + (act_h - ch) / 2;

    DrawColor cbg = draw_color(th->chrome_bg.r, th->chrome_bg.g, th->chrome_bg.b, 248);
    app_rect(app, (f32)cx, (f32)cy, (f32)cw, (f32)ch, cbg);
    mp_draw_box_outline(app, (f32)cx, (f32)cy, (f32)cw, (f32)ch, 1.0f, active_brd);
    app_rect(app, (f32)cx + 1.0f, (f32)cy + 4.0f, 4.0f, Max(8.0f, (f32)ch - 8.0f), active_brd);

    DrawRect cclip = draw_rect(cx + 14, cy + 6, Max(24, cw - 26), Max(24, ch - 12));
    i32 ty = cy + 12;
    char fit[160];

    if (d->badge[0]) {
        ui_fit_ellipsis_px(app, FONT_BOLD, base_fpx, d->badge, (f32)(cclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
        app_text(app, (f32)(cx + 16), (f32)ty, cclip, accent, UI_BOLD, "%s", fit);
        ty += line_step;
    }
    if (d->title[0] && ty + line_step <= cy + ch - 4) {
        ui_fit_ellipsis_px(app, FONT_BOLD, base_fpx, d->title, (f32)(cclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
        app_text(app, (f32)(cx + 16), (f32)ty, cclip, th->text, UI_BOLD, "%s", fit);
        ty += line_step + 2;
    }
    if (d->line1[0] && ty + line_step <= cy + ch - 4) {
        ui_fit_ellipsis_px(app, FONT_REGULAR, base_fpx, d->line1, (f32)(cclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
        app_text(app, (f32)(cx + 16), (f32)ty, cclip, th->text_muted, 0, "%s", fit);
        ty += line_step;
    }
    if (d->line2[0] && ty + line_step <= cy + ch - 4) {
        DrawColor c2 = (d->line3[0] || (!d->is_warn && !d->is_sf_accent && d->line2[0] == '+')) ? th->ok : th->text_dim;
        ui_fit_ellipsis_px(app, FONT_REGULAR, base_fpx, d->line2, (f32)(cclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
        app_text(app, (f32)(cx + 16), (f32)ty, cclip, c2, 0, "%s", fit);
        ty += line_step;
    }
    if (d->line3[0] && ty + line_step <= cy + ch - 4) {
        ui_fit_ellipsis_px(app, FONT_REGULAR, base_fpx, d->line3, (f32)(cclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
        app_text(app, (f32)(cx + 16), (f32)ty, cclip, th->text_dim, 0, "%s", fit);
    }
}
