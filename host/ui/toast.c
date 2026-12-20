#include "widget_helpers.h"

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
