#ifndef MANAGERC_PANEL_CHROME_H
#define MANAGERC_PANEL_CHROME_H

/* Panel Chrome Workshop (Phase 5B — Single-Seam Geometry):
 * Three live-switchable pane header / border / tab surface treatments built on ui_theme():
 *   0. Tonal lift       -- single-seam neutral headers; active pane gets gentle Oklab lift + 2px accent
 *   1. Oklab wrapper    -- treemap-directory-wrapper inspired calm Oklab tint (C=0.022) + 1px active hairline
 *   2. Minimal hairline -- File-Pilot/Tufte flat surfaces; inactive headers match panel_bg, 2px neutral focus edge */

static i32 g_panel_chrome_live = PANEL_CHROME_OKLAB_TINT;

typedef struct {
    DrawColor header_bg;
    DrawColor header_top_accent;
    DrawColor header_bottom_rule;
    DrawColor frame_border;
    DrawColor tab_strip_bg;
    DrawColor tab_active_bg;
    DrawColor tab_inactive_bg;
    DrawColor tab_active_fg;
    DrawColor tab_inactive_fg;
    DrawColor tab_top_edge;
    DrawColor tab_sep;
    int frame_pad;
    int accent_height;
} PanelChromeColors;

static PanelChromeColors panel_chrome_resolve(i32 style_id, int is_active, int is_floating) {
    PanelChromeColors c;
    MemoryZero(&c, sizeof c);
    const UITheme *t = ui_theme();
    i32 st = Clamp(0, style_id, PANEL_CHROME_COUNT - 1);
    f32 h_cool = tm_deg_to_rad(248.0f);
    f32 h_act  = tm_deg_to_rad(245.0f);

    if (st == PANEL_CHROME_CLASSIC) {
        /* Tonal lift: zero double borders on tiled panes; calm tonal separation on active header. */
        c.header_bg = is_active ? t->chrome_active_bg : t->chrome_bg;
        c.header_top_accent = is_active ? t->focus_border : draw_color(0, 0, 0, 0);
        c.header_bottom_rule = t->seam;
        c.frame_border = is_floating
            ? (is_active ? t->focus_border : t->popup_border)
            : draw_color(0, 0, 0, 0);
        c.tab_strip_bg = t->sunken_bg;
        c.tab_active_bg = c.header_bg;
        c.tab_inactive_bg = t->panel_bg;
        c.tab_active_fg = t->text;
        c.tab_inactive_fg = t->text_muted;
        c.tab_top_edge = is_active ? t->focus_border : t->border;
        c.tab_sep = t->seam;
        c.frame_pad = is_floating ? 1 : 0;
        c.accent_height = is_active ? 2 : 0;
        return c;
    }

    if (st == PANEL_CHROME_OKLAB_TINT) {
        /* Oklab wrapper: restrained perceptual tint + single-seam focus hairline. */
        if (is_active) {
            if (t->is_light) {
                c.header_bg = oklab_lerp(t->chrome_active_bg, t->accent_subtle, 0.45f);
                c.header_top_accent = t->focus_border;
                c.header_bottom_rule = oklab_lerp(t->seam, t->focus_border, 0.35f);
                c.frame_border = is_floating ? t->focus_border : oklab_lerp(t->border, t->focus_border, 0.55f);
                c.tab_strip_bg = t->sunken_bg;
                c.tab_active_bg = c.header_bg;
                c.tab_inactive_bg = t->panel_bg;
                c.tab_top_edge = t->focus_border;
                c.tab_sep = t->seam;
            } else {
                c.header_bg = oklab_lerp(t->chrome_active_bg, oklch_to_srgb(0.28f, 0.028f, h_act, 255), 0.65f);
                c.header_top_accent = oklch_to_srgb(0.460f, 0.052f, h_act, 255);
                c.header_bottom_rule = oklch_to_srgb(0.340f, 0.024f, h_act, 255);
                c.frame_border = oklch_to_srgb(is_floating ? 0.54f : 0.45f, 0.048f, h_act, 255);
                c.tab_strip_bg = t->sunken_bg;
                c.tab_active_bg = c.header_bg;
                c.tab_inactive_bg = t->panel_bg;
                c.tab_top_edge = t->focus_border;
                c.tab_sep = t->seam;
            }
            c.tab_active_fg = t->text;
            c.tab_inactive_fg = t->text_muted;
            c.frame_pad = 1;
            c.accent_height = 1;
        } else {
            c.header_bg = t->chrome_bg;
            c.header_top_accent = draw_color(0, 0, 0, 0);
            c.header_bottom_rule = t->seam;
            c.frame_border = is_floating ? t->popup_border : draw_color(0, 0, 0, 0);
            c.tab_strip_bg = t->sunken_bg;
            c.tab_active_bg = c.header_bg;
            c.tab_inactive_bg = t->panel_bg;
            c.tab_active_fg = t->text;
            c.tab_inactive_fg = t->text_muted;
            c.tab_top_edge = t->border;
            c.tab_sep = t->seam;
            c.frame_pad = is_floating ? 1 : 0;
            c.accent_height = 0;
        }
        return c;
    }

    /* PANEL_CHROME_ESSENCE_FRAME: Minimal hairline — inactive headers flush with panel_bg,
     * zero color noise, crisp 2px neutral focus edge on active pane. */
    if (is_active) {
        c.header_bg = t->chrome_active_bg;
        c.header_top_accent = t->is_light ? t->border_hot : oklch_to_srgb(0.60f, 0.016f, h_cool, 255);
        c.header_bottom_rule = t->border;
        c.frame_border = is_floating ? t->border_hot : draw_color(0, 0, 0, 0);
        c.tab_strip_bg = t->sunken_bg;
        c.tab_active_bg = c.header_bg;
        c.tab_inactive_bg = t->panel_bg;
        c.tab_active_fg = t->text;
        c.tab_inactive_fg = t->text_muted;
        c.tab_top_edge = c.header_top_accent;
        c.tab_sep = t->seam;
        c.accent_height = 2;
    } else {
        c.header_bg = t->panel_bg;
        c.header_top_accent = draw_color(0, 0, 0, 0);
        c.header_bottom_rule = t->seam;
        c.frame_border = is_floating ? t->border : draw_color(0, 0, 0, 0);
        c.tab_strip_bg = t->sunken_bg;
        c.tab_active_bg = c.header_bg;
        c.tab_inactive_bg = t->sunken_bg;
        c.tab_active_fg = t->text_muted;
        c.tab_inactive_fg = t->text_dim;
        c.tab_top_edge = t->seam;
        c.tab_sep = t->seam;
        c.accent_height = 0;
    }
    c.frame_pad = is_floating ? 1 : 0;
    return c;
}

typedef struct {
    int active;
    int floating;
    int has_tabs;
} PaneHeaderDrawInfo;

static void pane_header_draw(App *app, DrawRect bounds, void *data) {
    const PaneHeaderDrawInfo *info = (const PaneHeaderDrawInfo *)data;
    int active = info ? info->active : 0;
    int floating = info ? info->floating : 0;
    int has_tabs = info ? info->has_tabs : 0;
    PanelChromeColors c = panel_chrome_resolve(g_panel_chrome_live, active, floating);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, c.header_bg);
    if (!has_tabs && c.accent_height > 0 && c.header_top_accent.a > 0) {
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)c.accent_height, c.header_top_accent);
    }
    app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, c.header_bottom_rule);
}

typedef struct {
    int active;
    int floating;
} PaneTabStripDrawInfo;

static void pane_tab_strip_draw(App *app, DrawRect bounds, void *data) {
    const PaneTabStripDrawInfo *info = (const PaneTabStripDrawInfo *)data;
    int active = info ? info->active : 0;
    int floating = info ? info->floating : 0;
    PanelChromeColors c = panel_chrome_resolve(g_panel_chrome_live, active, floating);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, c.tab_strip_bg);
    app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, c.tab_sep);
}

typedef struct {
    int tab_active;
    int pane_active;
    int floating;
    int dragged;
} PaneTabItemDrawInfo;

static void pane_tab_item_draw(App *app, DrawRect bounds, void *data) {
    const PaneTabItemDrawInfo *info = (const PaneTabItemDrawInfo *)data;
    int tab_active = info ? info->tab_active : 0;
    int pane_active = info ? info->pane_active : 0;
    int floating = info ? info->floating : 0;
    int dragged = info ? info->dragged : 0;
    PanelChromeColors c = panel_chrome_resolve(g_panel_chrome_live, pane_active, floating);
    DrawColor bg = tab_active ? c.tab_active_bg : c.tab_inactive_bg;
    if (dragged) bg = ui_theme()->accent_subtle;
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, bg);
    if (tab_active) {
        /* Top crisp highlight + erase bottom hairline so active tab fuses into header. */
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, 2.0f, c.tab_top_edge);
        app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, bg);
    } else {
        app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, c.tab_sep);
    }
    /* Crisp right hairline separator between tabs. */
    app_rect(app, (f32)(bounds.x + bounds.w - 1), (f32)(bounds.y + 3), 1.0f, (f32)Max(1, bounds.h - 6), c.tab_sep);
}

static void pane_floating_grip_draw(App *app, DrawRect bounds, void *data) {
    int active = data ? *(const int *)data : 0;
    PanelChromeColors c = panel_chrome_resolve(g_panel_chrome_live, active, 1);
    DrawColor dot = c.frame_border.a > 0 ? c.frame_border : ui_theme()->border_hot;
    /* Subtle 3-dot diagonal resize grip in bottom-right corner. */
    int rx = bounds.x + bounds.w - 4;
    int ry = bounds.y + bounds.h - 4;
    app_rect(app, (f32)rx, (f32)ry, 2.0f, 2.0f, dot);
    app_rect(app, (f32)(rx - 4), (f32)ry, 2.0f, 2.0f, dot);
    app_rect(app, (f32)rx, (f32)(ry - 4), 2.0f, 2.0f, dot);
}

#endif /* MANAGERC_PANEL_CHROME_H */
