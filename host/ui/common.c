#include "widget_helpers.h"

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

/* --- Live-Preview Theme Dropdown --- */

UIWidget *ui_theme_dropdown_ex(App *app, const char *key,
                               i32 *committed_id, i32 *preview_id,
                               const char *const *labels, const char *tooltip,
                               b32 *out_changed) {
    if (out_changed) *out_changed = 0;
    if (!app || !committed_id) return NULL;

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
                               labels ? labels : k_theme_names, UI_THEME_COUNT);
    if (dd && tooltip && tooltip[0]) {
        dd->tooltip = tooltip;
    }
    b32 changed = dd ? ui_signal(app, dd).changed : 0;
    if (out_changed) *out_changed = changed;

    local_preview = Clamp(0, local_preview, UI_THEME_COUNT - 1);
    if (preview_id) *preview_id = local_preview;
    ui_set_theme_preset((UIThemeId)local_preview);
    return dd;
}

b32 ui_theme_dropdown(App *app, const char *key, i32 *committed_id, i32 *preview_id) {
    b32 changed = 0;
    ui_theme_dropdown_ex(app, key, committed_id, preview_id, NULL, NULL, &changed);
    return changed;
}
