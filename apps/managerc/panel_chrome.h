#ifndef MANAGERC_PANEL_CHROME_H
#define MANAGERC_PANEL_CHROME_H

/* Panel Chrome Workshop (Milestone 4):
 * Three live-switchable pane header / border / tab surface treatments:
 *   0. Classic        -- neutral slate header + 2px top blue accent on active panes
 *   1. Oklab tint     -- treemap-directory-wrapper-inspired subtle Oklab tinted header
 *                        + crisp 1px enclosing hairline border (zero loud chrome)
 *   2. Essence frame  -- EssenceOS-inspired flat tonal elevation with quiet inactive
 *                        headers, flush active tabs, and crisp neutral focus hairline */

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
    i32 st = Clamp(0, style_id, PANEL_CHROME_COUNT - 1);

    if (st == PANEL_CHROME_CLASSIC) {
        c.header_bg = is_active ? (DrawColor){34, 40, 50, 255} : (DrawColor){27, 31, 39, 255};
        c.header_top_accent = is_active ? (DrawColor){78, 140, 218, 255} : (DrawColor){0, 0, 0, 0};
        c.header_bottom_rule = SEAM_BG;
        c.frame_border = is_floating
            ? (is_active ? (DrawColor){84, 138, 208, 255} : (DrawColor){66, 76, 92, 255})
            : (DrawColor){0, 0, 0, 0};
        c.tab_strip_bg = (DrawColor){20, 23, 30, 255};
        c.tab_active_bg = c.header_bg;
        c.tab_inactive_bg = (DrawColor){24, 28, 35, 255};
        c.tab_active_fg = (DrawColor){236, 241, 248, 255};
        c.tab_inactive_fg = (DrawColor){142, 152, 168, 255};
        c.tab_top_edge = is_active ? (DrawColor){84, 146, 224, 255} : (DrawColor){66, 76, 92, 255};
        c.tab_sep = (DrawColor){38, 44, 54, 255};
        c.frame_pad = is_floating ? 1 : 0;
        c.accent_height = is_active ? 2 : 0;
        return c;
    }

    if (st == PANEL_CHROME_OKLAB_TINT) {
        /* Treemap-directory-wrapper inspired: perceptually uniform Oklab luminance &
         * restrained chroma tint on the active header paired with a crisp 1px hairline. */
        f32 hue_rad = tm_deg_to_rad(246.0f);
        if (is_active) {
            c.header_bg = oklch_to_srgb(0.305f, 0.032f, hue_rad, 255);
            c.header_top_accent = oklch_to_srgb(0.425f, 0.048f, hue_rad, 255);
            c.header_bottom_rule = oklch_to_srgb(0.385f, 0.036f, hue_rad, 255);
            c.frame_border = oklch_to_srgb(is_floating ? 0.57f : 0.51f, 0.064f, hue_rad, 255);
            c.tab_strip_bg = oklch_to_srgb(0.225f, 0.016f, hue_rad, 255);
            c.tab_active_bg = c.header_bg;
            c.tab_inactive_bg = oklch_to_srgb(0.250f, 0.015f, hue_rad, 255);
            c.tab_active_fg = oklch_to_srgb(0.93f, 0.012f, hue_rad, 255);
            c.tab_inactive_fg = oklch_to_srgb(0.68f, 0.014f, hue_rad, 255);
            c.tab_top_edge = oklch_to_srgb(0.58f, 0.072f, hue_rad, 255);
            c.tab_sep = oklch_to_srgb(0.32f, 0.022f, hue_rad, 255);
            c.accent_height = 1;
        } else {
            c.header_bg = oklch_to_srgb(0.248f, 0.011f, tm_deg_to_rad(250.0f), 255);
            c.header_top_accent = (DrawColor){0, 0, 0, 0};
            c.header_bottom_rule = oklch_to_srgb(0.300f, 0.012f, tm_deg_to_rad(250.0f), 255);
            c.frame_border = oklch_to_srgb(is_floating ? 0.40f : 0.32f, 0.014f, tm_deg_to_rad(250.0f), 255);
            c.tab_strip_bg = oklch_to_srgb(0.212f, 0.010f, tm_deg_to_rad(250.0f), 255);
            c.tab_active_bg = c.header_bg;
            c.tab_inactive_bg = oklch_to_srgb(0.225f, 0.010f, tm_deg_to_rad(250.0f), 255);
            c.tab_active_fg = oklch_to_srgb(0.82f, 0.008f, tm_deg_to_rad(250.0f), 255);
            c.tab_inactive_fg = oklch_to_srgb(0.60f, 0.010f, tm_deg_to_rad(250.0f), 255);
            c.tab_top_edge = oklch_to_srgb(0.38f, 0.014f, tm_deg_to_rad(250.0f), 255);
            c.tab_sep = oklch_to_srgb(0.28f, 0.012f, tm_deg_to_rad(250.0f), 255);
            c.accent_height = 0;
        }
        c.frame_pad = 1;
        return c;
    }

    /* PANEL_CHROME_ESSENCE_FRAME: flat tonal elevation, zero colored bars, crisp neutral hairline. */
    if (is_active) {
        c.header_bg = (DrawColor){35, 39, 47, 255};
        c.header_top_accent = (DrawColor){0, 0, 0, 0};
        c.header_bottom_rule = (DrawColor){54, 60, 72, 255};
        c.frame_border = is_floating ? (DrawColor){120, 132, 152, 255} : (DrawColor){96, 108, 128, 255};
        c.tab_strip_bg = (DrawColor){22, 25, 31, 255};
        c.tab_active_bg = c.header_bg;
        c.tab_inactive_bg = (DrawColor){26, 29, 36, 255};
        c.tab_active_fg = (DrawColor){242, 246, 252, 255};
        c.tab_inactive_fg = (DrawColor){146, 154, 168, 255};
        c.tab_top_edge = (DrawColor){132, 144, 164, 255};
        c.tab_sep = (DrawColor){46, 52, 62, 255};
    } else {
        c.header_bg = (DrawColor){23, 26, 32, 255};
        c.header_top_accent = (DrawColor){0, 0, 0, 0};
        c.header_bottom_rule = (DrawColor){38, 43, 52, 255};
        c.frame_border = is_floating ? (DrawColor){64, 72, 86, 255} : (DrawColor){44, 50, 60, 255};
        c.tab_strip_bg = (DrawColor){19, 22, 27, 255};
        c.tab_active_bg = c.header_bg;
        c.tab_inactive_bg = (DrawColor){21, 24, 30, 255};
        c.tab_active_fg = (DrawColor){196, 202, 214, 255};
        c.tab_inactive_fg = (DrawColor){126, 134, 148, 255};
        c.tab_top_edge = (DrawColor){56, 63, 76, 255};
        c.tab_sep = (DrawColor){36, 41, 50, 255};
    }
    c.frame_pad = 1;
    c.accent_height = 0;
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
    if (dragged) bg = oklch_to_srgb(0.36f, 0.055f, tm_deg_to_rad(244.0f), 255);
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
    DrawColor dot = c.frame_border.a > 0 ? c.frame_border : (DrawColor){96, 108, 128, 255};
    /* Subtle 3-dot diagonal resize grip in bottom-right corner. */
    int rx = bounds.x + bounds.w - 4;
    int ry = bounds.y + bounds.h - 4;
    app_rect(app, (f32)rx, (f32)ry, 2.0f, 2.0f, dot);
    app_rect(app, (f32)(rx - 4), (f32)ry, 2.0f, 2.0f, dot);
    app_rect(app, (f32)rx, (f32)(ry - 4), 2.0f, 2.0f, dot);
}

#endif /* MANAGERC_PANEL_CHROME_H */
