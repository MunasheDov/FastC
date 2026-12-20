#include "fastc.h"
#include "oklab.h"

static UITheme g_ui_themes[UI_THEME_COUNT];
static UITheme g_ui_theme_active;
static UIThemeId g_ui_theme_id;
static int g_ui_theme_ready;

static f32 ui__sqrtf(f32 x) {
    if (x <= 0.0f) return 0.0f;
    u32 u = oklab__f2u(x);
    f32 y = oklab__u2f((u >> 1) + 0x1fc00000u);
    y = 0.5f * (y + x / y);
    y = 0.5f * (y + x / y);
    y = 0.5f * (y + x / y);
    return y;
}

static DrawColor ui__oklab_uc(f32 L, f32 C, f32 ua, f32 ub, u8 alpha) {
    return oklab_to_srgb((Oklab){ .L = L, .a = C * ua, .b = C * ub }, alpha);
}

static void ui_init_themes(void) {
    if (g_ui_theme_ready) return;
    g_ui_theme_ready = 1;
    const f32 deg = 3.14159265f / 180.0f;
    f32 h_cool = 248.0f * deg;
    f32 h_act  = 244.0f * deg;
    f32 h_red  = 24.0f  * deg;
    f32 h_ok   = 152.0f * deg;
    f32 h_warn = 78.0f  * deg;
    f32 h_warm = 86.0f  * deg;
    f32 h_ink  = 250.0f * deg;
    f32 h_mid  = 258.0f * deg;
    f32 h_hc   = 225.0f * deg;

    g_ui_themes[UI_THEME_SLATE_DARK] = (UITheme){
        .canvas_bg         = oklch_to_srgb(0.165f, 0.010f, h_cool, 255),
        .panel_bg          = oklch_to_srgb(0.205f, 0.011f, h_cool, 255),
        .sunken_bg         = oklch_to_srgb(0.180f, 0.010f, h_cool, 255),
        .chrome_bg         = oklch_to_srgb(0.232f, 0.012f, h_cool, 255),
        .chrome_active_bg  = oklch_to_srgb(0.268f, 0.020f, h_act,  255),
        .control_bg        = oklch_to_srgb(0.265f, 0.013f, h_cool, 255),
        .control_hot_bg    = oklch_to_srgb(0.315f, 0.016f, h_cool, 255),
        .control_active_bg = oklch_to_srgb(0.238f, 0.014f, h_cool, 255),
        .primary_bg        = oklch_to_srgb(0.345f, 0.056f, h_act,  255),
        .primary_hot_bg    = oklch_to_srgb(0.395f, 0.066f, h_act,  255),
        .primary_border    = oklch_to_srgb(0.560f, 0.082f, h_act,  255),
        .danger_bg         = oklch_to_srgb(0.335f, 0.085f, h_red,  255),
        .danger_border     = oklch_to_srgb(0.540f, 0.125f, h_red,  255),
        .seam              = oklch_to_srgb(0.295f, 0.013f, h_cool, 255),
        .border            = oklch_to_srgb(0.355f, 0.015f, h_cool, 255),
        .border_hot        = oklch_to_srgb(0.455f, 0.022f, h_cool, 255),
        .focus_border      = oklch_to_srgb(0.565f, 0.078f, h_act,  255),
        .accent_fill       = oklch_to_srgb(0.460f, 0.072f, h_act,  255),
        .text              = oklch_to_srgb(0.915f, 0.008f, h_cool, 255),
        .text_muted        = oklch_to_srgb(0.700f, 0.012f, h_cool, 255),
        .text_dim          = oklch_to_srgb(0.500f, 0.010f, h_cool, 255),
        .popup_bg          = oklch_to_srgb(0.228f, 0.013f, h_cool, 255),
        .popup_border      = oklch_to_srgb(0.385f, 0.018f, h_cool, 255),
        .ok                = oklch_to_srgb(0.680f, 0.120f, h_ok,   255),
        .warn              = oklch_to_srgb(0.760f, 0.130f, h_warn, 255),
        .err               = oklch_to_srgb(0.640f, 0.165f, h_red,  255),
        .accent_subtle     = oklch_to_srgb(0.275f, 0.036f, h_act,  255),
        .row_hover         = oklch_to_srgb(0.245f, 0.012f, h_cool, 255),
        .row_selected      = oklch_to_srgb(0.295f, 0.044f, h_act,  255),
        .row_playing       = oklch_to_srgb(0.265f, 0.042f, h_ok,   255),
        .scrim             = draw_color(0, 0, 0, 140),
        .text_on_accent    = oklch_to_srgb(0.960f, 0.006f, h_act,  255),
        .is_light          = 0,
    };

    g_ui_themes[UI_THEME_PAPER_LIGHT] = (UITheme){
        .canvas_bg         = oklch_to_srgb(0.965f, 0.008f, h_warm, 255),
        .panel_bg          = oklch_to_srgb(0.985f, 0.005f, h_warm, 255),
        .sunken_bg         = oklch_to_srgb(0.935f, 0.010f, h_warm, 255),
        .chrome_bg         = oklch_to_srgb(0.925f, 0.009f, h_warm, 255),
        .chrome_active_bg  = oklch_to_srgb(0.875f, 0.022f, h_cool, 255),
        .control_bg        = oklch_to_srgb(0.955f, 0.007f, h_warm, 255),
        .control_hot_bg    = oklch_to_srgb(0.905f, 0.012f, h_warm, 255),
        .control_active_bg = oklch_to_srgb(0.860f, 0.016f, h_warm, 255),
        .primary_bg        = oklch_to_srgb(0.460f, 0.115f, h_cool, 255),
        .primary_hot_bg    = oklch_to_srgb(0.410f, 0.125f, h_cool, 255),
        .primary_border    = oklch_to_srgb(0.360f, 0.110f, h_cool, 255),
        .danger_bg         = oklch_to_srgb(0.480f, 0.155f, h_red,  255),
        .danger_border     = oklch_to_srgb(0.390f, 0.145f, h_red,  255),
        .seam              = oklch_to_srgb(0.870f, 0.010f, h_warm, 255),
        .border            = oklch_to_srgb(0.790f, 0.012f, h_warm, 255),
        .border_hot        = oklch_to_srgb(0.620f, 0.020f, h_warm, 255),
        .focus_border      = oklch_to_srgb(0.470f, 0.130f, h_cool, 255),
        .accent_fill       = oklch_to_srgb(0.480f, 0.120f, h_cool, 255),
        .text              = oklch_to_srgb(0.210f, 0.012f, h_ink,  255),
        .text_muted        = oklch_to_srgb(0.415f, 0.012f, h_ink,  255),
        .text_dim          = oklch_to_srgb(0.575f, 0.010f, h_ink,  255),
        .popup_bg          = oklch_to_srgb(0.990f, 0.004f, h_warm, 255),
        .popup_border      = oklch_to_srgb(0.740f, 0.012f, h_warm, 255),
        .ok                = oklch_to_srgb(0.480f, 0.125f, h_ok,   255),
        .warn              = oklch_to_srgb(0.580f, 0.135f, h_warn, 255),
        .err               = oklch_to_srgb(0.490f, 0.165f, h_red,  255),
        .accent_subtle     = oklch_to_srgb(0.905f, 0.032f, h_cool, 255),
        .row_hover         = oklch_to_srgb(0.925f, 0.009f, h_warm, 255),
        .row_selected      = oklch_to_srgb(0.880f, 0.042f, h_cool, 255),
        .row_playing       = oklch_to_srgb(0.905f, 0.042f, h_ok,   255),
        .scrim             = draw_color(30, 28, 24, 96),
        .text_on_accent    = oklch_to_srgb(0.985f, 0.004f, h_warm, 255),
        .is_light          = 1,
    };

    g_ui_themes[UI_THEME_MIDNIGHT] = (UITheme){
        .canvas_bg         = oklch_to_srgb(0.085f, 0.008f, h_mid,  255),
        .panel_bg          = oklch_to_srgb(0.130f, 0.010f, h_mid,  255),
        .sunken_bg         = oklch_to_srgb(0.065f, 0.007f, h_mid,  255),
        .chrome_bg         = oklch_to_srgb(0.155f, 0.012f, h_mid,  255),
        .chrome_active_bg  = oklch_to_srgb(0.205f, 0.025f, 252.0f * deg, 255),
        .control_bg        = oklch_to_srgb(0.195f, 0.013f, h_mid,  255),
        .control_hot_bg    = oklch_to_srgb(0.255f, 0.018f, h_mid,  255),
        .control_active_bg = oklch_to_srgb(0.165f, 0.014f, h_mid,  255),
        .primary_bg        = oklch_to_srgb(0.320f, 0.070f, 252.0f * deg, 255),
        .primary_hot_bg    = oklch_to_srgb(0.375f, 0.082f, 252.0f * deg, 255),
        .primary_border    = oklch_to_srgb(0.575f, 0.105f, 252.0f * deg, 255),
        .danger_bg         = oklch_to_srgb(0.305f, 0.095f, h_red,  255),
        .danger_border     = oklch_to_srgb(0.560f, 0.145f, h_red,  255),
        .seam              = oklch_to_srgb(0.230f, 0.012f, h_mid,  255),
        .border            = oklch_to_srgb(0.295f, 0.016f, h_mid,  255),
        .border_hot        = oklch_to_srgb(0.425f, 0.026f, h_mid,  255),
        .focus_border      = oklch_to_srgb(0.590f, 0.100f, 252.0f * deg, 255),
        .accent_fill       = oklch_to_srgb(0.465f, 0.092f, 252.0f * deg, 255),
        .text              = oklch_to_srgb(0.925f, 0.008f, h_mid,  255),
        .text_muted        = oklch_to_srgb(0.695f, 0.014f, h_mid,  255),
        .text_dim          = oklch_to_srgb(0.480f, 0.012f, h_mid,  255),
        .popup_bg          = oklch_to_srgb(0.145f, 0.012f, h_mid,  255),
        .popup_border      = oklch_to_srgb(0.340f, 0.020f, h_mid,  255),
        .ok                = oklch_to_srgb(0.700f, 0.130f, h_ok,   255),
        .warn              = oklch_to_srgb(0.780f, 0.140f, h_warn, 255),
        .err               = oklch_to_srgb(0.660f, 0.175f, h_red,  255),
        .accent_subtle     = oklch_to_srgb(0.215f, 0.040f, 252.0f * deg, 255),
        .row_hover         = oklch_to_srgb(0.175f, 0.013f, h_mid,  255),
        .row_selected      = oklch_to_srgb(0.245f, 0.052f, 252.0f * deg, 255),
        .row_playing       = oklch_to_srgb(0.215f, 0.048f, h_ok,   255),
        .scrim             = draw_color(0, 0, 0, 175),
        .text_on_accent    = oklch_to_srgb(0.970f, 0.005f, 252.0f * deg, 255),
        .is_light          = 0,
    };

    g_ui_themes[UI_THEME_HIGH_CONTRAST] = (UITheme){
        .canvas_bg         = draw_color(0, 0, 0, 255),
        .panel_bg          = draw_color(14, 14, 18, 255),
        .sunken_bg         = draw_color(6, 6, 8, 255),
        .chrome_bg         = draw_color(24, 24, 30, 255),
        .chrome_active_bg  = oklch_to_srgb(0.340f, 0.095f, h_hc,   255),
        .control_bg        = draw_color(32, 32, 38, 255),
        .control_hot_bg    = draw_color(52, 54, 64, 255),
        .control_active_bg = draw_color(22, 24, 30, 255),
        .primary_bg        = oklch_to_srgb(0.390f, 0.125f, h_hc,   255),
        .primary_hot_bg    = oklch_to_srgb(0.455f, 0.135f, h_hc,   255),
        .primary_border    = oklch_to_srgb(0.750f, 0.140f, h_hc,   255),
        .danger_bg         = oklch_to_srgb(0.380f, 0.145f, h_red,  255),
        .danger_border     = oklch_to_srgb(0.740f, 0.195f, h_red,  255),
        .seam              = draw_color(104, 108, 120, 255),
        .border            = draw_color(156, 160, 174, 255),
        .border_hot        = draw_color(235, 238, 245, 255),
        .focus_border      = oklch_to_srgb(0.840f, 0.145f, h_warn, 255),
        .accent_fill       = oklch_to_srgb(0.560f, 0.140f, h_hc,   255),
        .text              = draw_color(255, 255, 255, 255),
        .text_muted        = draw_color(218, 222, 230, 255),
        .text_dim          = draw_color(170, 174, 184, 255),
        .popup_bg          = draw_color(12, 12, 16, 255),
        .popup_border      = draw_color(210, 214, 224, 255),
        .ok                = oklch_to_srgb(0.800f, 0.175f, h_ok,   255),
        .warn              = oklch_to_srgb(0.865f, 0.165f, h_warn, 255),
        .err               = oklch_to_srgb(0.720f, 0.210f, h_red,  255),
        .accent_subtle     = oklch_to_srgb(0.260f, 0.065f, h_hc,   255),
        .row_hover         = draw_color(38, 40, 48, 255),
        .row_selected      = oklch_to_srgb(0.320f, 0.090f, h_hc,   255),
        .row_playing       = oklch_to_srgb(0.300f, 0.090f, h_ok,   255),
        .scrim             = draw_color(0, 0, 0, 210),
        .text_on_accent    = draw_color(255, 255, 255, 255),
        .is_light          = 0,
    };

    g_ui_theme_id = UI_THEME_SLATE_DARK;
    g_ui_theme_active = g_ui_themes[UI_THEME_SLATE_DARK];
}

const UITheme *ui_theme(void) {
    ui_init_themes();
    return &g_ui_theme_active;
}

const UITheme *ui_theme_preset(UIThemeId id) {
    ui_init_themes();
    if ((int)id < 0 || (int)id >= UI_THEME_COUNT) id = UI_THEME_SLATE_DARK;
    return &g_ui_themes[id];
}

const char *ui_theme_preset_name(UIThemeId id) {
    switch (id) {
        case UI_THEME_SLATE_DARK:    return "Slate Dark";
        case UI_THEME_PAPER_LIGHT:   return "Paper Light";
        case UI_THEME_MIDNIGHT:      return "Midnight";
        case UI_THEME_HIGH_CONTRAST: return "High Contrast";
        default:                     return "Slate Dark";
    }
}

UIThemeId ui_theme_active_id(void) {
    ui_init_themes();
    return g_ui_theme_id;
}

void ui_set_theme(const UITheme *theme) {
    ui_init_themes();
    if (!theme) return;
    g_ui_theme_active = *theme;
    for (int i = 0; i < UI_THEME_COUNT; i++) {
        if (theme == &g_ui_themes[i]) {
            g_ui_theme_id = (UIThemeId)i;
            break;
        }
    }
}

void ui_set_theme_preset(UIThemeId id) {
    ui_init_themes();
    if ((int)id < 0 || (int)id >= UI_THEME_COUNT) id = UI_THEME_SLATE_DARK;
    g_ui_theme_id = id;
    g_ui_theme_active = g_ui_themes[id];
}

UITheme ui_theme_with_accent(const UITheme *base, DrawColor accent) {
    ui_init_themes();
    UITheme out = base ? *base : g_ui_theme_active;
    Oklab lab = oklab_from_srgb(accent);
    f32 c = ui__sqrtf(lab.a * lab.a + lab.b * lab.b);
    f32 ua = c > 0.001f ? (lab.a / c) : 0.0f;
    f32 ub = c > 0.001f ? (lab.b / c) : 0.0f;
    f32 base_c = Clamp(0.0f, c, 0.22f);
    if (out.is_light) {
        out.primary_bg     = ui__oklab_uc(0.460f, Clamp(0.0f, base_c, 0.140f), ua, ub, 255);
        out.primary_hot_bg = ui__oklab_uc(0.405f, Clamp(0.0f, base_c * 1.08f, 0.155f), ua, ub, 255);
        out.primary_border = ui__oklab_uc(0.355f, Clamp(0.0f, base_c, 0.135f), ua, ub, 255);
        out.focus_border   = ui__oklab_uc(0.470f, Clamp(0.0f, base_c * 1.10f, 0.160f), ua, ub, 255);
        out.accent_fill    = ui__oklab_uc(0.480f, Clamp(0.0f, base_c, 0.150f), ua, ub, 255);
        out.accent_subtle  = ui__oklab_uc(0.905f, Clamp(0.0f, base_c * 0.30f, 0.042f), ua, ub, 255);
        out.row_selected   = ui__oklab_uc(0.875f, Clamp(0.0f, base_c * 0.38f, 0.055f), ua, ub, 255);
    } else {
        out.primary_bg     = ui__oklab_uc(0.345f, Clamp(0.0f, base_c * 0.72f, 0.095f), ua, ub, 255);
        out.primary_hot_bg = ui__oklab_uc(0.395f, Clamp(0.0f, base_c * 0.85f, 0.115f), ua, ub, 255);
        out.primary_border = ui__oklab_uc(0.560f, Clamp(0.0f, base_c, 0.145f), ua, ub, 255);
        out.focus_border   = ui__oklab_uc(0.585f, Clamp(0.0f, base_c * 1.05f, 0.155f), ua, ub, 255);
        out.accent_fill    = ui__oklab_uc(0.470f, Clamp(0.0f, base_c * 0.92f, 0.135f), ua, ub, 255);
        out.accent_subtle  = ui__oklab_uc(0.270f, Clamp(0.0f, base_c * 0.42f, 0.050f), ua, ub, 255);
        out.row_selected   = ui__oklab_uc(0.295f, Clamp(0.0f, base_c * 0.55f, 0.068f), ua, ub, 255);
    }
    Oklab pbg = oklab_from_srgb(out.primary_bg);
    out.text_on_accent = pbg.L > 0.65f
        ? ui__oklab_uc(0.180f, 0.008f, ua, ub, 255)
        : ui__oklab_uc(0.970f, 0.005f, ua, ub, 255);
    return out;
}

void ui_apply_role(UIWidget *w, UIRole role) {
    if (!w) return;
    w->role = (u8)role;
    const UITheme *t = ui_theme();
    if (role == UI_ROLE_QUIET) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = draw_color(0, 0, 0, 0);
        w->bg_hot = t->control_hot_bg;
        w->bg_active = t->control_active_bg;
        w->border = draw_color(0, 0, 0, 0);
        w->border_hot = t->border;
        w->color = t->text_muted;
        w->color_hot = t->text;
        w->radius = 3.0f;
    } else if (role == UI_ROLE_SECONDARY || role == UI_ROLE_DROPDOWN) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = t->control_bg;
        w->bg_hot = t->control_hot_bg;
        w->bg_active = t->control_active_bg;
        w->border = t->border;
        w->border_hot = t->border_hot;
        w->color = t->text;
        w->color_hot = t->text;
        w->radius = 3.0f;
    } else if (role == UI_ROLE_PRIMARY) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = t->primary_bg;
        w->bg_hot = t->primary_hot_bg;
        w->bg_active = t->is_light ? t->primary_border : t->control_active_bg;
        w->border = t->primary_border;
        w->border_hot = t->focus_border;
        w->color = t->text_on_accent;
        w->color_hot = t->text_on_accent;
        w->radius = 3.0f;
    } else if (role == UI_ROLE_DANGER) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = t->danger_bg;
        w->bg_hot = t->danger_border;
        w->bg_active = t->is_light ? t->danger_border : t->control_active_bg;
        w->border = t->danger_border;
        w->border_hot = t->danger_border;
        w->color = t->text_on_accent;
        w->color_hot = t->text_on_accent;
        w->radius = 3.0f;
    } else if (role == UI_ROLE_CHECKBOX) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND | UI_DRAW_CHECKBOX | UI_ALIGN_LEFT;
        w->background = draw_color(0, 0, 0, 0);
        w->bg_hot = draw_color(t->control_hot_bg.r, t->control_hot_bg.g, t->control_hot_bg.b, 140);
        w->bg_active = t->control_active_bg;
        w->border = draw_color(0, 0, 0, 0);
        w->border_hot = draw_color(0, 0, 0, 0);
        w->color = t->text;
        w->color_hot = t->text;
        w->accent = t->focus_border;
        w->radius = 3.0f;
    } else if (role == UI_ROLE_PILL) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = t->chrome_bg;
        w->bg_hot = t->control_hot_bg;
        w->bg_active = t->control_active_bg;
        w->border = t->border;
        w->border_hot = t->border_hot;
        w->color = t->text_muted;
        w->color_hot = t->text;
        w->radius = 3.0f;
    }
}
